#include "vm.h"
#include "classfile.h"
#include "csg.h"
#include "loader.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define FRAME_CAP 64
#define HEAP_CAP 512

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
} Frame;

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
    OBJ_METHOD_HANDLE     /* ldc MethodHandle：text=可读摘要 */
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
    LoadedClass *inst_class; /* OBJ_INSTANCE 所属类 */
    ClValue *slots;       /* OBJ_INSTANCE 非 static 字段槽 */
    int slot_count;
    int monitor_count;    /* synchronized 单线程可重入计数 */
} Obj;

typedef struct {
    ClassLoader *loader;       /* 应用类加载器 */
    Frame frames[FRAME_CAP];   /* 调用栈 */
    int frame_count;           /* 当前有效帧数 */
    int trace;                 /* 非 0 时打印字节码执行踪迹 */
    Obj heap[HEAP_CAP];        /* 运行时堆：字符串与数组对象 */
    int heap_count;            /* 已分配堆对象数量 */
} Vm;

static Obj *heap_get(Vm *vm, int handle) {
    if (handle < 0 || handle >= vm->heap_count) return NULL;
    Obj *o = &vm->heap[handle];
    return o->kind == OBJ_FREE ? NULL : o;
}

static int heap_alloc(Vm *vm, ObjKind kind) {
    if (vm->heap_count >= HEAP_CAP) {
        fprintf(stderr, "csgv: heap exhausted\n");
        return -1;
    }
    int handle = vm->heap_count++;
    Obj *o = &vm->heap[handle];
    memset(o, 0, sizeof(*o));
    o->kind = (uint8_t)kind;
    return handle;
}

static void heap_release(Vm *vm) {
    for (int i = 0; i < vm->heap_count; i++) {
        if (vm->heap[i].text_owned) free((char *)vm->heap[i].text);
        free(vm->heap[i].ints);
        free(vm->heap[i].longs);
        free(vm->heap[i].floats);
        free(vm->heap[i].doubles);
        free(vm->heap[i].refs);
        free(vm->heap[i].elem_cls);
        free(vm->heap[i].slots);
        vm->heap[i].text = NULL;
        vm->heap[i].text_owned = 0;
        vm->heap[i].ints = NULL;
        vm->heap[i].longs = NULL;
        vm->heap[i].floats = NULL;
        vm->heap[i].doubles = NULL;
        vm->heap[i].refs = NULL;
        vm->heap[i].elem_cls = NULL;
        vm->heap[i].slots = NULL;
        vm->heap[i].inst_class = NULL;
        vm->heap[i].slot_count = 0;
    }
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
    return o->text ? o->text : "";
}

static int ensure_initialized(Vm *vm, LoadedClass *lc);
static int string_alloc(Vm *vm, const char *text, size_t len);

static const char *value_as_string(Vm *vm, const Value *v) {
    if (v->kind == VAL_NULL) return "null";
    if (v->kind == VAL_REF) {
        Obj *o = heap_get(vm, v->data);
        const char *s = string_text_of(o);
        if (s) return s;
    }
    fprintf(stderr, "csgv: invalid reference value\n");
    return NULL;
}

static int intern_string(Vm *vm, ClassFile *cf, uint16_t cp_index) {
    if (!cf || cp_index == 0 || cp_index >= cf->cp_count) return -1;
    CpEntry *e = &cf->cp[cp_index];
    if (e->tag != 8) return -1;
    const char *text = cf_utf8(cf, e->u.class_ref.name_index);
    if (!text) return -1;
    /* 按文本全局去重，避免多类常量池下标碰撞；ldc 字符串具有驻留身份。 */
    for (int i = 0; i < vm->heap_count; i++) {
        Obj *o = &vm->heap[i];
        if (string_is_object(o) && o->text && strcmp(o->text, text) == 0) {
            return i;
        }
    }
    return string_alloc(vm, text, strlen(text));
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
        fprintf(stderr, "csgv: array type mismatch in %s\n", what);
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
};

enum { INDY_LINK_NONE = 0, INDY_LINK_OK = 1, INDY_LINK_BAD = 2 };
enum { INDY_KIND_CONCAT_CONST = 1, INDY_KIND_CONCAT = 2, INDY_KIND_LAMBDA = 3 };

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
            size_t len = (size_t)(end - p) + 1;
            if (len != 18 || strncmp(p, "Ljava/lang/String;", 18) != 0) {
                fprintf(stderr, "csgv: invokedynamic: unsupported parameter type %.*s\n",
                        (int)len, p);
                return -1;
            }
            kinds[n++] = 'S';
            p = end + 1;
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

/* ---------------- LambdaMetafactory：运行时合成代理类 ---------------- */

static int find_field_index(const ClassFile *cf, const char *name);
static int instance_slot_index(const ClassFile *cf, int field_index);
static int instance_base(Vm *vm, LoadedClass *lc);
static int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc);
static int desc_arg_slots(const char *d);
static int desc_is_wide(const char *desc);
static int desc_slot_width(const char *desc);
static Value vm_alloc_exception(Vm *vm, const char *class_name);
static int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc);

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
static void emit_lambda_cast(ClassFile *cf, Buffer *code,
                             const char *source, const char *target,
                             size_t target_len) {
    if (!cf || !code || !target || target_len == 0) return;
    if (target[0] != 'L' && target[0] != '[') return;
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
                                       int impl_owner_iface) {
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
    cf.interfaces_count = 1;
    cf.interfaces = calloc(1, sizeof(uint16_t));
    if (!cf.interfaces) { cf_free(&cf); return NULL; }
    cf.interfaces[0] = iface_cls;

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
                       const BootstrapMethod *bsm) {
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

    LoadedClass *lc = build_lambda_class(vm, iface, name, sam_desc, desc,
                                         impl_owner, impl_name, impl_desc,
                                         impl_kind, impl_owner_iface);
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
    Obj *o = &vm->heap[h];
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
        if (strcmp(bname, "metafactory") != 0) {
            fprintf(stderr, "csgv: unsupported LambdaMetafactory method %s\n", bname);
            return -1;
        }
        if (link_lambda(vm, cf, cs, name, desc, bsm) != 0) return -1;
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
static const char *cp_class_utf8(const ClassFile *cf, uint16_t index);
static void frame_leave_sync(Vm *vm, Frame *f);
static void frame_pop(Vm *vm, Frame *f);

static Value vm_alloc_exception(Vm *vm, const char *class_name) {
    if (!vm || !vm->loader || !class_name) return v_null();
    LoadedClass *lc = cl_load(vm->loader, class_name);
    if (!lc) return v_null();
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return v_null();
    vm->heap[h].inst_class = lc;
    if (init_instance_slots(vm, &vm->heap[h], lc) != 0) return v_null();
    return v_ref(h);
}

static int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc) {
    uint32_t pc = throw_pc;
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
                return 0;
            }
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
    fprintf(stderr, "%s\n", ename);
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
        fprintf(stderr, "csgv: monitorenter bad reference\n");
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
static int frame_begin_call(Frame *nf, const MethodInfo *callee, LoadedClass *decl,
                            Frame *caller, int argc, int has_this, uint32_t caller_at) {
    memset(nf, 0, sizeof(*nf));
    if (frame_alloc_slots(nf, callee) != 0) return -1;
    int need = argc + (has_this ? 1 : 0);
    if (need > nf->locals_cap) {
        fprintf(stderr, "csgv: max_locals=%d too small for %d arg slots\n",
                nf->locals_cap, need);
        frame_release(nf);
        return -1;
    }
    if (!caller || caller->sp < need) {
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
    frame_release(f);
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
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        const char *fn = cf_utf8(cf, cf->fields[i].name_index);
        if (fn && strcmp(fn, name) == 0) return (int)i;
    }
    return -1;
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
    if (!name || strcmp(name, "java/lang/Object") == 0) return NULL;
    lc->super = cl_load(vm->loader, name);
    return lc->super;
}

/* 沿父类链查字段；成功时 owner 与 index 指向真正声明它的类 */
static int field_find_chain(Vm *vm, LoadedClass *lc, const char *name,
                            LoadedClass **owner, int *index) {
    int guard = 0;
    LoadedClass *c = lc;
    while (c && guard++ < 64) {
        int fi = find_field_index(&c->cf, name);
        if (fi >= 0) {
            if (owner) *owner = c;
            if (index) *index = fi;
            return 0;
        }
        c = ensure_super(vm, c);
    }
    return -1;
}

/* 父类链占用的实例槽数：父类字段在前，子类追加（long 占 2） */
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

/* 创建一个 java/lang/String 实例：真实对象槽 + char[] value + VM UTF-8 缓存。
   不做驻留去重；调用方按需先查 intern 表。 */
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
    Obj *so = &vm->heap[h];
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) return -1;

    LoadedClass *value_decl = NULL;
    int value_fi = -1;
    if (field_find_chain(vm, lc, "value", &value_decl, &value_fi) != 0) {
        fprintf(stderr, "csgv: java/lang/String.value field is missing\n");
        return -1;
    }
    int value_si = instance_base(vm, value_decl) +
                   instance_slot_index(&value_decl->cf, value_fi);
    if (value_si < 0 || value_si >= so->slot_count) return -1;

    int ah = heap_alloc(vm, OBJ_CHAR_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &vm->heap[ah];
    ao->length = 0;
    ao->ints = malloc((len > 0 ? len : 1) * sizeof(int32_t));
    if (!ao->ints) {
        fprintf(stderr, "csgv: out of memory for String.value\n");
        return -1;
    }
    int32_t units = 0;
    if (utf8_decode_to_units((const uint8_t *)text, len, ao->ints, &units) != 0) {
        fprintf(stderr, "csgv: malformed UTF-8 in String constant\n");
        return -1;
    }
    ao->length = units;

    so->slots[value_si].kind = VAL_REF;
    so->slots[value_si].data = ah;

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
    Obj *so = &vm->heap[h];
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) return -1;

    LoadedClass *value_decl = NULL;
    int value_fi = -1;
    if (field_find_chain(vm, lc, "value", &value_decl, &value_fi) != 0) {
        fprintf(stderr, "csgv: java/lang/String.value field is missing\n");
        return -1;
    }
    int value_si = instance_base(vm, value_decl) +
                   instance_slot_index(&value_decl->cf, value_fi);
    if (value_si < 0 || value_si >= so->slot_count) return -1;

    int ah = heap_alloc(vm, OBJ_CHAR_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &vm->heap[ah];
    ao->length = count;
    ao->ints = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    if (!ao->ints) {
        fprintf(stderr, "csgv: out of memory for String.value\n");
        return -1;
    }
    if (count > 0) memcpy(ao->ints, units, (size_t)count * sizeof(int32_t));

    so->slots[value_si].kind = VAL_REF;
    so->slots[value_si].data = ah;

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
    uint16_t ci = lc->cf.interfaces[i];
    if (ci == 0 || ci >= lc->cf.cp_count || lc->cf.cp[ci].tag != 7) return NULL;
    const char *name = cf_utf8(&lc->cf, lc->cf.cp[ci].u.class_ref.name_index);
    if (!name) return NULL;
    return cl_load(vm->loader, name);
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
static LoadedClass *method_owner(Vm *vm, LoadedClass *lc, const char *name,
                                 const char *desc, const MethodInfo **out) {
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

/* instanceof / checkcast：Object/String 特判；引用数组按组件子类型（协变） */
static int value_instanceof(Vm *vm, const Value *val, const char *target) {
    if (!target || val->kind == VAL_NULL) return 0;
    if (val->kind != VAL_REF) return 0;
    Obj *o = heap_get(vm, val->data);
    if (!o) return 0;
    if (o->kind == OBJ_INSTANCE && o->inst_class) {
        if (target[0] == '[') return 0;
        if (strcmp(target, "java/lang/Object") == 0) return 1;
        LoadedClass *lc = cl_load(vm->loader, target);
        if (!lc) return 0;
        return class_is_subtype(vm, o->inst_class, lc);
    }
    if (o->kind == OBJ_STRING) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/String") == 0;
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
    if (!o || o->kind != OBJ_INSTANCE) {
        fprintf(stderr, "csgv: expected instance object in %s\n", opname ? opname : "instance op");
        return NULL;
    }
    return o;
}

static int intern_class_obj(Vm *vm, const char *binary_name) {
    if (!vm || !binary_name) return -1;
    for (int i = 0; i < vm->heap_count; i++) {
        if (vm->heap[i].kind == OBJ_CLASS && vm->heap[i].text &&
            strcmp(vm->heap[i].text, binary_name) == 0) {
            return i;
        }
    }
    int handle = heap_alloc(vm, OBJ_CLASS);
    if (handle < 0) return -1;
    char *copy = vm_dup_str(binary_name);
    if (!copy) {
        fprintf(stderr, "csgv: out of memory for Class\n");
        return -1;
    }
    vm->heap[handle].text = copy;
    vm->heap[handle].text_owned = 1;
    return handle;
}

static int intern_method_type(Vm *vm, const char *desc) {
    if (!vm || !desc) return -1;
    for (int i = 0; i < vm->heap_count; i++) {
        if (vm->heap[i].kind == OBJ_METHOD_TYPE && vm->heap[i].text &&
            strcmp(vm->heap[i].text, desc) == 0) {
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
    vm->heap[handle].text = copy;
    vm->heap[handle].text_owned = 1;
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
    vm->heap[handle].text = copy;
    vm->heap[handle].text_owned = 1;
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

static int exec_loop(Vm *vm, int min_frames);

/* 准备：分配静态槽默认值；不跑 <clinit>。幂等。 */
static int ensure_prepared(Vm *vm, LoadedClass *lc) {
    if (!lc) return -1;
    if (lc->prep_state == CL_PREP_DONE) return 0;
    if (prepare_statics(vm, lc) != 0) return -1;
    lc->prep_state = CL_PREP_DONE;
    return 0;
}

static int ensure_initialized(Vm *vm, LoadedClass *lc) {
    if (!vm || !lc) return -1;
    if (lc->init_state == CL_INIT_DONE) return 0;
    if (lc->init_state == CL_INIT_BUSY) return 0; /* 再入：用默认值 */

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
            if (ensure_initialized(vm, sup) != 0) return -1;
        }
    }

    lc->init_state = CL_INIT_BUSY;

    const MethodInfo *clinit = cf_find_method_named(&lc->cf, "<clinit>");
    if (clinit && clinit->code) {
        if (vm->frame_count >= FRAME_CAP) {
            fprintf(stderr, "csgv: call stack overflow in <clinit>\n");
            return -1;
        }
        int base = vm->frame_count;
        Frame nf;
        memset(&nf, 0, sizeof(nf));
        if (frame_alloc_slots(&nf, clinit) != 0) return -1;
        nf.method = clinit;
        nf.clazz = &lc->cf;
        nf.owner = lc;
        nf.code = clinit->code;
        nf.code_len = clinit->code_len;
        nf.pc = 0;
        nf.sp = 0;
        nf.sync_handle = -1;
        if (frame_enter_sync(vm, &nf) != 0) {
            frame_release(&nf);
            return -1;
        }
        vm->frames[vm->frame_count++] = nf;
        if (exec_loop(vm, base) != 0) return -1;
    }

    lc->init_state = CL_INIT_DONE;
    return 0;
}

static int execute(Vm *vm) {
    return exec_loop(vm, 0);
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
            if (o && (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
                      o->kind == OBJ_METHOD_HANDLE || string_is_object(o))) {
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
    if (!arr || arr->kind != OBJ_CHAR_ARRAY || !arr->ints) return NULL;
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

static const NativeEntry NATIVES[] = {
    {"java/lang/String", "length", "()I", native_string_length},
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
};

/* 调用一个 native 方法：按 (owner, name, desc) 查表；表外的方法视为未实现。
   has_receiver=0 表示静态 native（S2 没有，但接口先留好）。 */
static int native_invoke(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                         int argc, int has_receiver, uint32_t call_pc) {
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!name || !desc) return -1;
    for (size_t i = 0; i < sizeof(NATIVES) / sizeof(NATIVES[0]); i++) {
        const NativeEntry *e = &NATIVES[i];
        if (strcmp(e->owner, decl->name) != 0) continue;
        if (strcmp(e->name, name) != 0 || strcmp(e->desc, desc) != 0) continue;
        if (!has_receiver) {
            fprintf(stderr, "csgv: native method %s.%s%s expects a receiver\n",
                    decl->name, name, desc);
            return -1;
        }
        return e->fn(vm, f, decl, m, argc, call_pc);
    }
    fprintf(stderr, "csgv: unsupported native method %s.%s%s\n", decl->name, name,
            desc);
    return -1;
}

static int exec_loop(Vm *vm, int min_frames) {
    for (;;) {
        if (vm->frame_count <= min_frames) return 0;
        Frame *f = &vm->frames[vm->frame_count - 1];
        if (f->sp < 0 || f->sp > f->stack_cap) {
            const char *mn = (f->method && f->clazz)
                                 ? cf_utf8(f->clazz, f->method->name_index) : NULL;
            fprintf(stderr, "csgv: operand stack overflow (sp=%d cap=%d method=%s pc=%u)\n",
                    f->sp, f->stack_cap, mn ? mn : "?", f->pc);
            return -1;
        }
        if (f->pc >= f->code_len) {
            fprintf(stderr, "csgv: method fell off the end\n");
            return -1;
        }
        uint32_t at = f->pc;
        uint8_t op = f->code[f->pc++];
        if (vm->trace) {
            const char *kind = "empty";
            if (f->sp > 0) {
                uint8_t k = f->stack[f->sp - 1].kind;
                kind = k == VAL_INT ? "int" : (k == VAL_REF ? "ref" : "null");
            }
            printf("[%04u] op=0x%02x sp=%d top=%s frame=%d\n",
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
                if (push_long(f, 0) != 0) return -1;
                break;
            case 0x0a: /* lconst_1 */
                if (push_long(f, 1) != 0) return -1;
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
                if (push_double(f, 0.0) != 0) return -1;
                break;
            case 0x0f: /* dconst_1 */
                if (push_double(f, 1.0) != 0) return -1;
                break;
            case 0x10: /* bipush */
                if (f->pc + 1 > f->code_len) return -1;
                f->stack[f->sp++] = v_int((int8_t)f->code[f->pc++]);
                break;
            case 0x11: /* sipush */
                if (f->pc + 2 > f->code_len) return -1;
                f->stack[f->sp++] = v_int((int16_t)rd_u2(f->code + f->pc));
                f->pc += 2;
                break;
            case 0x12:   /* ldc：1 字节常量池下标 */
            case 0x13: { /* ldc_w：2 字节常量池下标 */
                uint16_t idx;
                if (op == 0x12) {
                    if (f->pc + 1 > f->code_len) return -1;
                    idx = f->code[f->pc++];
                } else {
                    if (f->pc + 2 > f->code_len) return -1;
                    idx = rd_u2(f->code + f->pc);
                    f->pc += 2;
                }
                if (!f->clazz || push_ldc(vm, f, idx) != 0) return -1;
                break;
            }
            case 0x14: { /* ldc2_w：CONSTANT_Long / CONSTANT_Double */
                if (f->pc + 2 > f->code_len || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                if (idx == 0 || idx >= f->clazz->cp_count) return -1;
                CpEntry *e = &f->clazz->cp[idx];
                if (e->tag == 5) {
                    int64_t lv = ((int64_t)(uint64_t)e->u.lval.hi << 32) |
                                 (int64_t)(uint64_t)e->u.lval.lo;
                    if (push_long(f, lv) != 0) return -1;
                } else if (e->tag == 6) {
                    uint64_t bits = ((uint64_t)e->u.lval.hi << 32) |
                                    (uint64_t)e->u.lval.lo;
                    double dv = 0.0;
                    memcpy(&dv, &bits, sizeof(dv));
                    if (push_double(f, dv) != 0) return -1;
                } else {
                    fprintf(stderr, "csgv: ldc2_w expects CONSTANT_Long/Double\n");
                    return -1;
                }
                break;
            }
            case 0x15: /* iload */
            case 0x19: { /* aload */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap) return -1;
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            case 0x16: { /* lload */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (load_long_local(f, (int)index) != 0) return -1;
                break;
            }
            case 0x17: { /* fload */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap) return -1;
                if (f->locals[index].kind != VAL_FLOAT) return -1;
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            case 0x18: { /* dload */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (load_double_local(f, (int)index) != 0) return -1;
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
                if (load_long_local(f, op - 0x1e) != 0) return -1;
                break;
            case 0x22: /* fload_0 */
            case 0x23: /* fload_1 */
            case 0x24: /* fload_2 */
            case 0x25: { /* fload_3 */
                int slot = op - 0x22;
                if (f->locals[slot].kind != VAL_FLOAT) return -1;
                f->stack[f->sp++] = f->locals[slot];
                break;
            }
            case 0x26: /* dload_0 */
            case 0x27: /* dload_1 */
            case 0x28: /* dload_2 */
            case 0x29: /* dload_3 */
                if (load_double_local(f, op - 0x26) != 0) return -1;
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
                if (f->sp < 2) return -1;
                Value iv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int32_t index;
                if (value_as_int(&iv, &index)) return -1;
                if (av.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return -1;
                    break;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o) {
                    fprintf(stderr, "csgv: invalid reference value in aload\n");
                    return -1;
                }
                if (op == 0x32) {
                    if (!obj_is_ref_array(o->kind)) {
                        fprintf(stderr, "csgv: array type mismatch in aaload\n");
                        return -1;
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
                    if (!o) return -1;
                }
                if (index < 0 || index >= o->length) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0) return -1;
                    break;
                }
                if (op == 0x32) {
                    int32_t handle = o->refs[index];
                    f->stack[f->sp++] = handle < 0 ? v_null() : v_ref(handle);
                } else if (op == 0x2f) {
                    if (!o->longs) return -1;
                    if (push_long(f, o->longs[index]) != 0) return -1;
                } else if (op == 0x30) {
                    if (!o->floats) return -1;
                    f->stack[f->sp++] = v_float(o->floats[index]);
                } else if (op == 0x31) {
                    if (!o->doubles) return -1;
                    if (push_double(f, o->doubles[index]) != 0) return -1;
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
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap || f->sp < 1) return -1;
                f->locals[index] = f->stack[--f->sp];
                break;
            }
            case 0x37: { /* lstore */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                int64_t lv;
                if (pop_long(f, &lv) != 0) return -1;
                if (store_long_local(f, (int)index, lv) != 0) return -1;
                break;
            }
            case 0x38: { /* fstore */
                if (f->pc + 1 > f->code_len || f->sp < 1) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap) return -1;
                Value v = f->stack[--f->sp];
                if (v.kind != VAL_FLOAT) return -1;
                f->locals[index] = v;
                break;
            }
            case 0x39: { /* dstore */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                double dv;
                if (pop_double(f, &dv) != 0) return -1;
                if (store_double_local(f, (int)index, dv) != 0) return -1;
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
                if (pop_long(f, &lv) != 0) return -1;
                if (store_long_local(f, op - 0x3f, lv) != 0) return -1;
                break;
            }
            case 0x43: /* fstore_0 */
            case 0x44: /* fstore_1 */
            case 0x45: /* fstore_2 */
            case 0x46: { /* fstore_3 */
                if (f->sp < 1) return -1;
                Value v = f->stack[--f->sp];
                if (v.kind != VAL_FLOAT) return -1;
                f->locals[op - 0x43] = v;
                break;
            }
            case 0x47: /* dstore_0 */
            case 0x48: /* dstore_1 */
            case 0x49: /* dstore_2 */
            case 0x4a: { /* dstore_3 */
                double dv;
                if (pop_double(f, &dv) != 0) return -1;
                if (store_double_local(f, op - 0x47, dv) != 0) return -1;
                break;
            }
            case 0x4b: /* astore_0 */
            case 0x4c: /* astore_1 */
            case 0x4d: /* astore_2 */
            case 0x4e: /* astore_3 */
                f->locals[op - 0x4b] = f->stack[--f->sp];
                break;
            case 0x84: { /* iinc：局部变量加常量，javac 用它实现 i++ */
                if (f->pc + 2 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                int8_t delta = (int8_t)f->code[f->pc++];
                if (index >= f->locals_cap) return -1;
                int32_t cur;
                if (value_as_int(&f->locals[index], &cur)) return -1;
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
                    if (pop_long(f, &lval) != 0) return -1;
                } else if (op == 0x51) {
                    if (f->sp < 1) return -1;
                    if (value_as_float(&f->stack[--f->sp], &fval)) return -1;
                } else if (op == 0x52) {
                    if (pop_double(f, &dval) != 0) return -1;
                } else {
                    if (f->sp < 1) return -1;
                    val = f->stack[--f->sp];
                }
                if (f->sp < 2) return -1;
                Value iv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int32_t index;
                if (value_as_int(&iv, &index)) return -1;
                if (av.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return -1;
                    break;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o) {
                    fprintf(stderr, "csgv: invalid reference value in astore\n");
                    return -1;
                }
                if (op == 0x53) {
                    if (!obj_is_ref_array(o->kind)) {
                        fprintf(stderr, "csgv: array type mismatch in aastore\n");
                        return -1;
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
                    if (!o) return -1;
                }
                if (index < 0 || index >= o->length) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0) return -1;
                    break;
                }
                if (op == 0x53) {
                    if (val.kind == VAL_NULL) {
                        o->refs[index] = -1;
                    } else {
                        Obj *so = heap_get(vm, val.data);
                        if (!so) {
                            fprintf(stderr, "csgv: aastore bad element\n");
                            return -1;
                        }
                        if (o->kind == OBJ_STRING_ARRAY) {
                            if (!string_is_object(so)) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) return -1;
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
                                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) return -1;
                                    break;
                                }
                            } else if (so->kind != o->elem_kind) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) return -1;
                                break;
                            }
                        }
                        o->refs[index] = val.data;
                    }
                } else if (op == 0x50) {
                    if (!o->longs) return -1;
                    o->longs[index] = lval;
                } else if (op == 0x51) {
                    if (!o->floats) return -1;
                    o->floats[index] = fval;
                } else if (op == 0x52) {
                    if (!o->doubles) return -1;
                    o->doubles[index] = dval;
                } else {
                    int32_t x;
                    if (value_as_int(&val, &x)) return -1;
                    if (op == 0x54) x = (int32_t)(int8_t)x;
                    else if (op == 0x55) x = (int32_t)(uint16_t)x;
                    else if (op == 0x56) x = (int32_t)(int16_t)x;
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
                if (binary_int(vm, f, op, at) != 0) return -1;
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
                if (pop_long(f, &b) != 0 || pop_long(f, &a) != 0) return -1;
                int64_t r = 0;
                if (op == 0x61) r = a + b;
                else if (op == 0x65) r = a - b;
                else if (op == 0x69) r = a * b;
                else if (op == 0x6d || op == 0x71) {
                    if (b == 0) {
                        if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0) return -1;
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
                if (push_long(f, r) != 0) return -1;
                break;
            }
            case 0x79: /* lshl */
            case 0x7b: /* lshr */
            case 0x7d: { /* lushr */
                if (f->sp < 1) return -1;
                int32_t dist;
                if (value_as_int(&f->stack[--f->sp], &dist)) return -1;
                int64_t a;
                if (pop_long(f, &a) != 0) return -1;
                unsigned s = (unsigned)dist & 63u;
                int64_t r;
                if (op == 0x79) r = (int64_t)((uint64_t)a << s);
                else if (op == 0x7b) r = a >> s;
                else r = (int64_t)((uint64_t)a >> s);
                if (push_long(f, r) != 0) return -1;
                break;
            }
            case 0x74: { /* ineg */
                if (f->sp < 1) return -1;
                int32_t x;
                if (value_as_int(&f->stack[f->sp - 1], &x)) return -1;
                f->stack[f->sp - 1] = v_int((int32_t)(0u - (uint32_t)x));
                break;
            }
            case 0x75: { /* lneg */
                int64_t x;
                if (pop_long(f, &x) != 0) return -1;
                if (push_long(f, (int64_t)(0ull - (uint64_t)x)) != 0) return -1;
                break;
            }
            case 0x76: { /* fneg */
                if (f->sp < 1) return -1;
                float x;
                if (value_as_float(&f->stack[f->sp - 1], &x)) return -1;
                f->stack[f->sp - 1] = v_float(-x);
                break;
            }
            case 0x77: { /* dneg */
                double x;
                if (pop_double(f, &x) != 0) return -1;
                if (push_double(f, -x) != 0) return -1;
                break;
            }
            case 0x62: /* fadd */
            case 0x66: /* fsub */
            case 0x6a: /* fmul */
            case 0x6e: /* fdiv */
            case 0x72: { /* frem */
                if (f->sp < 2) return -1;
                float b, a;
                if (value_as_float(&f->stack[f->sp - 1], &b)) return -1;
                if (value_as_float(&f->stack[f->sp - 2], &a)) return -1;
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
                if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0) return -1;
                double r;
                if (op == 0x63) r = a + b;
                else if (op == 0x67) r = a - b;
                else if (op == 0x6b) r = a * b;
                else if (op == 0x6f) r = a / b;
                else r = fmod(a, b);
                if (push_double(f, r) != 0) return -1;
                break;
            }
            case 0x85: { /* i2l */
                if (f->sp < 1) return -1;
                int32_t x;
                if (value_as_int(&f->stack[--f->sp], &x)) return -1;
                if (push_long(f, (int64_t)x) != 0) return -1;
                break;
            }
            case 0x86: { /* i2f */
                if (f->sp < 1) return -1;
                int32_t x;
                if (value_as_int(&f->stack[--f->sp], &x)) return -1;
                f->stack[f->sp++] = v_float((float)x);
                break;
            }
            case 0x87: { /* i2d */
                if (f->sp < 1) return -1;
                int32_t x;
                if (value_as_int(&f->stack[--f->sp], &x)) return -1;
                if (push_double(f, (double)x) != 0) return -1;
                break;
            }
            case 0x88: { /* l2i */
                int64_t x;
                if (pop_long(f, &x) != 0) return -1;
                f->stack[f->sp++] = v_int((int32_t)x);
                break;
            }
            case 0x89: { /* l2f */
                int64_t x;
                if (pop_long(f, &x) != 0) return -1;
                f->stack[f->sp++] = v_float((float)x);
                break;
            }
            case 0x8a: { /* l2d */
                int64_t x;
                if (pop_long(f, &x) != 0) return -1;
                if (push_double(f, (double)x) != 0) return -1;
                break;
            }
            case 0x8b: { /* f2i */
                if (f->sp < 1) return -1;
                float x;
                if (value_as_float(&f->stack[--f->sp], &x)) return -1;
                f->stack[f->sp++] = v_int((int32_t)x);
                break;
            }
            case 0x8c: { /* f2l */
                if (f->sp < 1) return -1;
                float x;
                if (value_as_float(&f->stack[--f->sp], &x)) return -1;
                if (push_long(f, (int64_t)x) != 0) return -1;
                break;
            }
            case 0x8d: { /* f2d */
                if (f->sp < 1) return -1;
                float x;
                if (value_as_float(&f->stack[--f->sp], &x)) return -1;
                if (push_double(f, (double)x) != 0) return -1;
                break;
            }
            case 0x8e: { /* d2i */
                double x;
                if (pop_double(f, &x) != 0) return -1;
                f->stack[f->sp++] = v_int((int32_t)x);
                break;
            }
            case 0x8f: { /* d2l */
                double x;
                if (pop_double(f, &x) != 0) return -1;
                if (push_long(f, (int64_t)x) != 0) return -1;
                break;
            }
            case 0x90: { /* d2f */
                double x;
                if (pop_double(f, &x) != 0) return -1;
                f->stack[f->sp++] = v_float((float)x);
                break;
            }
            case 0x91: { /* i2b */
                int32_t x;
                if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0) return -1;
                f->stack[f->sp++] = v_int((int32_t)(int8_t)x);
                break;
            }
            case 0x92: { /* i2c */
                int32_t x;
                if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0) return -1;
                f->stack[f->sp++] = v_int(x & 0xFFFF);
                break;
            }
            case 0x93: { /* i2s */
                int32_t x;
                if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0) return -1;
                f->stack[f->sp++] = v_int((int32_t)(int16_t)x);
                break;
            }
            case 0x94: { /* lcmp */
                int64_t b, a;
                if (pop_long(f, &b) != 0 || pop_long(f, &a) != 0) return -1;
                int32_t r = (a > b) ? 1 : ((a < b) ? -1 : 0);
                f->stack[f->sp++] = v_int(r);
                break;
            }
            case 0x95: /* fcmpl */
            case 0x96: { /* fcmpg */
                if (f->sp < 2) return -1;
                float b, a;
                if (value_as_float(&f->stack[f->sp - 1], &b)) return -1;
                if (value_as_float(&f->stack[f->sp - 2], &a)) return -1;
                f->sp -= 2;
                f->stack[f->sp++] = v_int(fcmp_result(a, b, op == 0x96));
                break;
            }
            case 0x97: /* dcmpl */
            case 0x98: { /* dcmpg */
                double b, a;
                if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0) return -1;
                f->stack[f->sp++] = v_int(dcmp_result(a, b, op == 0x98));
                break;
            }
            case 0x99: /* ifeq */
            case 0x9a: /* ifne */
            case 0x9b: /* iflt */
            case 0x9c: /* ifge */
            case 0x9d: /* ifgt */
            case 0x9e: { /* ifle */
                if (f->pc + 2 > f->code_len) return -1;
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 1) return -1;
                int32_t a;
                if (value_as_int(&f->stack[--f->sp], &a)) return -1;
                if (branch_cond(op, a, 0)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return -1;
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
                if (f->pc + 2 > f->code_len) return -1;
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 2) return -1;
                int32_t a, b;
                if (value_as_int(&f->stack[--f->sp], &b)) return -1;
                if (value_as_int(&f->stack[--f->sp], &a)) return -1;
                if (branch_cond(op, a, b)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return -1;
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0xa5: /* if_acmpeq */
            case 0xa6: { /* if_acmpne */
                if (f->pc + 2 > f->code_len) return -1;
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 2) return -1;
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
                    if (target < 0 || (uint32_t)target >= f->code_len) return -1;
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0xaa:   /* tableswitch */
            case 0xab: { /* lookupswitch */
                if (f->sp < 1) return -1;
                int32_t key;
                if (value_as_int(&f->stack[--f->sp], &key)) return -1;
                uint32_t sw_pc = at;
                uint32_t pad = (4 - ((sw_pc + 1) % 4)) % 4;
                if (f->pc + pad + 12 > f->code_len) return -1;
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
                if (target < 0 || (uint32_t)target >= f->code_len) return -1;
                f->pc = (uint32_t)target;
                break;
            }
            case 0xa7: { /* goto */
                if (f->pc + 2 > f->code_len) return -1;
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len) return -1;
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
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad getstatic constant\n");
                    return -1;
                }
                /* java/lang/System.out|err 走普通静态字段：值由 System.<clinit>
                   创建的 PrintStream 实例提供（S2 起不再是特判压 null） */
                /* 基本类型 / void 的 Class 字面量：javac 用 Wrapper.TYPE */
                if (strcmp(name, "TYPE") == 0) {
                    const char *bin = NULL;
                    if (strcmp(owner, "java/lang/Integer") == 0) bin = "I";
                    else if (strcmp(owner, "java/lang/Long") == 0) bin = "J";
                    else if (strcmp(owner, "java/lang/Float") == 0) bin = "F";
                    else if (strcmp(owner, "java/lang/Double") == 0) bin = "D";
                    else if (strcmp(owner, "java/lang/Boolean") == 0) bin = "Z";
                    else if (strcmp(owner, "java/lang/Byte") == 0) bin = "B";
                    else if (strcmp(owner, "java/lang/Character") == 0) bin = "C";
                    else if (strcmp(owner, "java/lang/Short") == 0) bin = "S";
                    else if (strcmp(owner, "java/lang/Void") == 0) bin = "V";
                    if (bin) {
                        int h = intern_class_obj(vm, bin);
                        if (h < 0) return -1;
                        f->stack[f->sp++] = v_ref(h);
                        break;
                    }
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                LoadedClass *decl = NULL;
                int fi = -1;
                if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                    !field_is_static(&decl->cf, fi)) {
                    fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                    return -1;
                }
                /* 初始化的是声明该字段的类，不是引用它的类（JVMS 5.5） */
                if (ensure_initialized(vm, decl) != 0) return -1;
                if (!decl->statics) return -1;
                int ss = static_slot_index(&decl->cf, fi);
                if (ss < 0) return -1;
                ClValue *sv = &decl->statics[ss];
                if (sv->kind == VAL_LONG) {
                    if (push_long(f, sv->ldata) != 0) return -1;
                } else if (sv->kind == VAL_DOUBLE) {
                    if (push_double(f, sv->ddata) != 0) return -1;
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
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                const char *fdesc = NULL;
                (void)ref_full(f->clazz, idx, &fdesc);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad putstatic constant\n");
                    return -1;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                LoadedClass *decl = NULL;
                int fi = -1;
                if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                    !field_is_static(&decl->cf, fi)) {
                    fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                    return -1;
                }
                /* 初始化的是声明该字段的类，不是引用它的类（JVMS 5.5） */
                if (ensure_initialized(vm, decl) != 0) return -1;
                if (!decl->statics) return -1;
                int ss = static_slot_index(&decl->cf, fi);
                if (ss < 0) return -1;
                const char *desc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                if (desc && desc[0] == 'J') {
                    int64_t lv;
                    if (pop_long(f, &lv) != 0) return -1;
                    decl->statics[ss].kind = VAL_LONG;
                    decl->statics[ss].ldata = lv;
                    decl->statics[ss + 1].kind = VAL_TOP;
                    decl->statics[ss + 1].data = 0;
                } else if (desc && desc[0] == 'D') {
                    double dv;
                    if (pop_double(f, &dv) != 0) return -1;
                    decl->statics[ss].kind = VAL_DOUBLE;
                    decl->statics[ss].ddata = dv;
                    decl->statics[ss + 1].kind = VAL_TOP;
                    decl->statics[ss + 1].data = 0;
                } else {
                    if (f->sp < 1) return -1;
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
                    return -1;
                }
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad getfield constant\n");
                    return -1;
                }
                Value recv = f->stack[--f->sp];
                if (recv.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return -1;
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "getfield");
                if (!inst || !inst->inst_class) return -1;
                /* JVMS 5.4.3.2：字段解析从常量池点名的类开始，而不是接收者的
                   实际类。这样 super.x 取到的才是父类那个字段（遮蔽场景）。 */
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (!class_is_subtype(vm, inst->inst_class, lc)) {
                    fprintf(stderr, "csgv: getfield receiver is not a %s\n", owner);
                    return -1;
                }
                LoadedClass *decl = NULL;
                int fi = -1;
                if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                    field_is_static(&decl->cf, fi)) {
                    fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                    return -1;
                }
                int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
                if (si < 0 || !inst->slots) return -1;
                ClValue *sv = &inst->slots[si];
                if (sv->kind == VAL_LONG) {
                    if (push_long(f, sv->ldata) != 0) return -1;
                } else if (sv->kind == VAL_DOUBLE) {
                    if (push_double(f, sv->ddata) != 0) return -1;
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
            case 0xb5: { /* putfield */
                if (f->pc + 2 > f->code_len || f->sp < 2 || !f->clazz ||
                    !vm->loader) {
                    return -1;
                }
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                const char *fdesc = NULL;
                (void)ref_full(f->clazz, idx, &fdesc);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad putfield constant\n");
                    return -1;
                }
                /* 先解析字段以知道是否类别 2，再按宽度弹栈 */
                LoadedClass *lc0 = cl_load(vm->loader, owner);
                if (!lc0) return -1;
                LoadedClass *decl0 = NULL;
                int fi0 = -1;
                if (field_find_chain(vm, lc0, name, &decl0, &fi0) != 0 ||
                    field_is_static(&decl0->cf, fi0)) {
                    fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                    return -1;
                }
                const char *desc = cf_utf8(&decl0->cf, decl0->cf.fields[fi0].desc_index);
                int64_t lv = 0;
                double dv = 0.0;
                Value val;
                memset(&val, 0, sizeof(val));
                if (desc && desc[0] == 'J') {
                    if (pop_long(f, &lv) != 0) return -1;
                } else if (desc && desc[0] == 'D') {
                    if (pop_double(f, &dv) != 0) return -1;
                } else {
                    val = f->stack[--f->sp];
                }
                Value recv = f->stack[--f->sp];
                if (recv.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return -1;
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "putfield");
                if (!inst || !inst->inst_class) return -1;
                /* 同 getfield：按点名类解析，super.x = v 才写父类那个槽 */
                if (!class_is_subtype(vm, inst->inst_class, lc0)) {
                    fprintf(stderr, "csgv: putfield receiver is not a %s\n", owner);
                    return -1;
                }
                LoadedClass *decl = decl0;
                int fi = fi0;
                int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
                if (si < 0 || !inst->slots) return -1;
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
                if (f->pc + 2 > f->code_len || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name) {
                    fprintf(stderr, "csgv: bad invokevirtual constant\n");
                    return -1;
                }
                if (!desc || !owner || !vm->loader) return -1;
                int argc = desc_arg_slots(desc);
                if (f->sp < argc + 1) return -1;
                /* 1) 链接期解析：常量池点名的类（含父链）里必须有这个方法 */
                LoadedClass *named = cl_load(vm->loader, owner);
                if (!named) return -1;
                const MethodInfo *declared = NULL;
                if (!method_owner(vm, named, name, desc, &declared)) {
                    fprintf(stderr, "csgv: unknown virtual method %s.%s\n",
                            owner, name);
                    return -1;
                }
                if (declared->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokevirtual on static method %s.%s\n",
                            owner, name);
                    return -1;
                }
                /* 2) 运行期选择：从接收者的实际类出发找最具体的实现
                      （JVMS 5.4.6 的方法选择，等价于 vtable 查表） */
                Value recv = f->stack[f->sp - 1 - argc];
                if (recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return -1;
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "invokevirtual");
                if (!inst || !inst->inst_class) return -1;
                if (!class_is_subtype(vm, inst->inst_class, named)) {
                    fprintf(stderr,
                            "csgv: invokevirtual receiver is not a %s (it is %s)\n",
                            owner, inst->inst_class->name);
                    return -1;
                }
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (select_impl(vm, inst->inst_class, name, desc, &decl, &callee) != 1 ||
                    !callee) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return -1;
                }
                /* native 方法没有 Code：交给原生注册表（JVMS 2.6） */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return -1;
                    break;
                }
                if ((callee->access_flags & ACC_ABSTRACT) || !callee->code) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return -1;
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                if (frame_begin_call(&nf, callee, decl, f, argc, 1, at) != 0) return -1;
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return -1;
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xb7: { /* invokespecial */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokespecial constant\n");
                    return -1;
                }
                /* Object.<init>：Bootstrap 有真实空方法则走通用路径；否则丢弃 this（兼容） */
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "<init>") == 0) {
                    LoadedClass *obj = cl_load(vm->loader, "java/lang/Object");
                    const MethodInfo *om =
                        obj ? cf_find_method(&obj->cf, "<init>", desc) : NULL;
                    if (!obj || !om || !om->code) {
                        if (f->sp < 1) return -1;
                        f->sp--;
                        break;
                    }
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (strcmp(name, "<init>") == 0) {
                    /* 构造器不继承（JLS 8.8）：只在点名的类里找，绝不沿父链上溯，
                       否则 B 的 super() 可能错误地命中 A 的父类构造器 */
                    const MethodInfo *m = cf_find_method(&lc->cf, name, desc);
                    if (m && m->code) {
                        decl = lc;
                        callee = m;
                    }
                } else {
                    /* super.m() 与 private 方法：静态绑定到点名的类（含父链） */
                    decl = method_owner(vm, lc, name, desc, &callee);
                }
                if (!decl || !callee) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return -1;
                }
                int argc = desc_arg_slots(desc);
                if (f->sp < argc + 1) return -1;
                Value special_recv = f->stack[f->sp - 1 - argc];
                if (special_recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return -1;
                    break;
                }
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return -1;
                    break;
                }
                if (!callee->code) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return -1;
                }
                if (ensure_initialized(vm, decl) != 0) return -1;
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                if (frame_begin_call(&nf, callee, decl, f, argc, 1, at) != 0) return -1;
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return -1;
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xb8: { /* invokestatic */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokestatic constant\n");
                    return -1;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                const MethodInfo *callee = NULL;
                LoadedClass *decl = method_owner(vm, lc, name, desc, &callee);
                if (!decl || !callee) {
                    fprintf(stderr, "csgv: unknown static method %s.%s\n",
                            owner, name);
                    return -1;
                }
                if (ensure_initialized(vm, decl) != 0) return -1;
                int argc = desc_arg_slots(desc);
                /* 静态 native（S2 没有使用，但路径先走通，错误信息才准确） */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 0, at) != 0) return -1;
                    break;
                }
                if (!callee->code) {
                    fprintf(stderr, "csgv: unknown static method %s.%s\n",
                            owner, name);
                    return -1;
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                if (frame_begin_call(&nf, callee, decl, f, argc, 0, at) != 0) return -1;
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return -1;
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xb9: { /* invokeinterface：index + count + 0 */
                if (f->pc + 4 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                uint8_t count = f->code[f->pc + 2];
                f->pc += 4;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokeinterface constant\n");
                    return -1;
                }
                int argc = desc_arg_slots(desc);
                if (argc < 0 || count != argc + 1) {
                    fprintf(stderr,
                            "csgv: invokeinterface count %u does not match %s\n",
                            count, desc);
                    return -1;
                }
                if (f->sp < argc + 1) return -1;
                /* 1) 链接期解析：从点名的接口出发（含父接口） */
                LoadedClass *iface = cl_load(vm->loader, owner);
                if (!iface) return -1;
                const MethodInfo *resolved = NULL;
                if (!iface_resolve(vm, iface, name, desc, &resolved)) {
                    fprintf(stderr, "csgv: unknown interface method %s.%s\n",
                            owner, name);
                    return -1;
                }
                if (resolved->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokeinterface on static method %s.%s\n",
                            owner, name);
                    return -1;
                }
                /* 2) 运行期选择：接收者的实际类（含接口默认方法） */
                Value recv = f->stack[f->sp - 1 - argc];
                if (recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return -1;
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "invokeinterface");
                if (!inst || !inst->inst_class) return -1;
                if (!class_is_subtype(vm, inst->inst_class, iface)) {
                    fprintf(stderr,
                            "csgv: invokeinterface receiver is not a %s (it is %s)\n",
                            owner, inst->inst_class->name);
                    return -1;
                }
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (select_impl(vm, inst->inst_class, name, desc, &decl, &callee) != 1 ||
                    !callee) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return -1;
                }
                /* 类的 native 实现经接口引用调用（I i = new C(); i.m()）：
                   接口方法本身不能是 native（JLS 9.4），但实现类的方法可以是，
                   选中后与 invokevirtual 走同一个原生分派。 */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return -1;
                    break;
                }
                if ((callee->access_flags & ACC_ABSTRACT) || !callee->code) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return -1;
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                if (frame_begin_call(&nf, callee, decl, f, argc, 1, at) != 0) return -1;
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return -1;
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xba: { /* invokedynamic */
                if (f->pc + 4 > f->code_len || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                /* JVMS 6.5：后两个字节必须为 0，留给将来使用 */
                if (f->code[f->pc + 2] != 0 || f->code[f->pc + 3] != 0) {
                    fprintf(stderr, "csgv: invokedynamic: nonzero reserved bytes\n");
                    return -1;
                }
                f->pc += 4;
                struct CsgCallSite *cs = NULL;
                if (indy_link(vm, f->owner, idx, &cs) != 0) return -1;
                if (indy_invoke(vm, f, cs) != 0) return -1;
                break;
            }
            case 0xad: { /* lreturn */
                int64_t lv;
                if (pop_long(f, &lv) != 0) return -1;
                if (vm->frame_count == 1) {
                    frame_leave_sync(vm, f);
                    printf("Result: %" PRId64 "\n", lv);
                    return 0;
                }
                frame_pop(vm, f);
                Frame *caller = &vm->frames[vm->frame_count - 1];
                if (push_long(caller, lv) != 0) return -1;
                break;
            }
            case 0xaf: { /* dreturn */
                double dv;
                if (pop_double(f, &dv) != 0) return -1;
                if (vm->frame_count == 1) {
                    frame_leave_sync(vm, f);
                    printf("Result: ");
                    print_double(dv);
                    return 0;
                }
                frame_pop(vm, f);
                Frame *caller = &vm->frames[vm->frame_count - 1];
                if (push_double(caller, dv) != 0) return -1;
                break;
            }
            case 0xac:   /* ireturn */
            case 0xae:   /* freturn */
            case 0xb0: { /* areturn：返回引用，javac 用于返回 String/对象的方法 */
                if (f->sp < 1) return -1;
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
                if (caller->sp >= caller->stack_cap) return -1;
                caller->stack[caller->sp++] = value;
                break;
            }
            case 0x57: /* pop */
                if (f->sp < 1) return -1;
                f->sp--;
                break;
            case 0x58: /* pop2：类别 2 值占两槽，或连弹两个类别 1 */
                if (f->sp < 2) return -1;
                f->sp -= 2;
                break;
            case 0x59: { /* dup */
                if (f->sp < 1) return -1;
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp] = f->stack[f->sp - 1];
                f->sp++;
                break;
            }
            case 0x5a: { /* dup_x1 */
                if (f->sp < 2 || f->sp >= f->stack_cap) return -1;
                Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = v1;
                f->stack[f->sp - 1] = v2;
                f->stack[f->sp++] = v1;
                break;
            }
            case 0x5b: { /* dup_x2 */
                if (f->sp < 3 || f->sp >= f->stack_cap) return -1;
                Value v1 = f->stack[f->sp - 1];
                f->stack[f->sp - 1] = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = f->stack[f->sp - 3];
                f->stack[f->sp - 3] = v1;
                f->stack[f->sp++] = v1;
                break;
            }
            case 0x5c: { /* dup2 */
                if (f->sp < 2 || f->sp + 2 > f->stack_cap) return -1;
                f->stack[f->sp] = f->stack[f->sp - 2];
                f->stack[f->sp + 1] = f->stack[f->sp - 1];
                f->sp += 2;
                break;
            }
            case 0x5d: { /* dup2_x1 */
                if (f->sp < 3 || f->sp + 2 > f->stack_cap) return -1;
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
                if (f->sp < 4 || f->sp + 2 > f->stack_cap) return -1;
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
                if (f->sp < 2) return -1;
                Value t = f->stack[f->sp - 1];
                f->stack[f->sp - 1] = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = t;
                break;
            }
            case 0xbb: { /* new */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t cls_idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *owner = NULL;
                if (cls_idx > 0 && cls_idx < f->clazz->cp_count &&
                    f->clazz->cp[cls_idx].tag == 7) {
                    owner = cf_utf8(f->clazz,
                                    f->clazz->cp[cls_idx].u.class_ref.name_index);
                }
                if (!owner) {
                    fprintf(stderr, "csgv: bad new class reference\n");
                    return -1;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                int h = heap_alloc(vm, OBJ_INSTANCE);
                if (h < 0) return -1;
                vm->heap[h].inst_class = lc;
                if (init_instance_slots(vm, &vm->heap[h], lc) != 0) return -1;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xbc: { /* newarray：int/long/float/double/byte/char/short */
                if (f->pc + 1 > f->code_len || f->sp < 1) return -1;
                uint8_t atype = f->code[f->pc++];
                int32_t len;
                if (value_as_int(&f->stack[f->sp - 1], &len)) return -1;
                ObjKind kind = OBJ_FREE;
                if (atype == 10) kind = OBJ_INT_ARRAY;
                else if (atype == 11) kind = OBJ_LONG_ARRAY;
                else if (atype == 6) kind = OBJ_FLOAT_ARRAY;
                else if (atype == 7) kind = OBJ_DOUBLE_ARRAY;
                else if (atype == 8) kind = OBJ_BYTE_ARRAY;
                else if (atype == 5) kind = OBJ_CHAR_ARRAY;
                else if (atype == 9) kind = OBJ_SHORT_ARRAY;
                else {
                    fprintf(stderr, "csgv: unsupported array element type %u\n", atype);
                    return -1;
                }
                if (len < 0) {
                    fprintf(stderr, "csgv: negative array size: %d\n", len);
                    return -1;
                }
                int h = heap_alloc(vm, kind);
                if (h < 0) return -1;
                vm->heap[h].length = len;
                if (kind == OBJ_LONG_ARRAY) {
                    vm->heap[h].longs =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(int64_t));
                    if (!vm->heap[h].longs) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                } else if (kind == OBJ_FLOAT_ARRAY) {
                    vm->heap[h].floats =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(float));
                    if (!vm->heap[h].floats) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                } else if (kind == OBJ_DOUBLE_ARRAY) {
                    vm->heap[h].doubles =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(double));
                    if (!vm->heap[h].doubles) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                } else {
                    vm->heap[h].ints =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(int32_t));
                    if (!vm->heap[h].ints) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                }
                f->sp--;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xc5: { /* multianewarray：dims=1..3；rank=2/3（锯齿可少于 rank） */
                if (f->pc + 3 > f->code_len || !f->clazz) return -1;
                uint16_t cls = rd_u2(f->code + f->pc);
                f->pc += 2;
                uint8_t dimensions = f->code[f->pc++];
                if (dimensions < 1 || dimensions > 3) {
                    fprintf(stderr, "csgv: multianewarray dims=%u not supported\n", dimensions);
                    return -1;
                }
                if (f->sp < (int)dimensions) return -1;
                const char *cls_name = cp_class_utf8(f->clazz, cls);
                int brackets = 0;
                while (cls_name && cls_name[brackets] == '[') brackets++;
                if (brackets < 2 || brackets > 3 || !cls_name) {
                    fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                            cls_name ? cls_name : "?");
                    return -1;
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
                        return -1;
                    }
                    size_t n = (size_t)(end - (leaf + 1));
                    leaf_cls = malloc(n + 1);
                    if (!leaf_cls) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                    memcpy(leaf_cls, leaf + 1, n);
                    leaf_cls[n] = 0;
                    leaf_kind = OBJ_REF_ARRAY;
                } else {
                    fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                            cls_name);
                    return -1;
                }
                int32_t sz[3] = {0, 0, 0};
                for (uint8_t di = 0; di < dimensions; di++) {
                    if (value_as_int(&f->stack[f->sp - (int)dimensions + (int)di],
                                     &sz[di])) {
                        free(leaf_cls);
                        return -1;
                    }
                    if (sz[di] < 0) {
                        free(leaf_cls);
                        fprintf(stderr, "csgv: negative array size\n");
                        return -1;
                    }
                }
                int outer_h = heap_alloc(vm, OBJ_REF_ARRAY);
                if (outer_h < 0) {
                    free(leaf_cls);
                    return -1;
                }
                vm->heap[outer_h].length = sz[0];
                vm->heap[outer_h].refs =
                    malloc((size_t)(sz[0] > 0 ? sz[0] : 1) * sizeof(int32_t));
                if (!vm->heap[outer_h].refs) {
                    free(leaf_cls);
                    fprintf(stderr, "csgv: out of memory\n");
                    return -1;
                }
                if (brackets == 2) {
                    /* 二维：外层 elem_kind 直接是一维数组 kind */
                    vm->heap[outer_h].elem_kind = (uint8_t)leaf_kind;
                    vm->heap[outer_h].elem_cls = leaf_cls;
                    leaf_cls = NULL;
                    if (dimensions == 1) {
                        for (int32_t i = 0; i < sz[0]; i++)
                            vm->heap[outer_h].refs[i] = -1;
                        f->sp -= 1;
                        f->stack[f->sp++] = v_ref(outer_h);
                        break;
                    }
                    for (int32_t i = 0; i < sz[0]; i++) {
                        int ih = heap_alloc(vm, leaf_kind);
                        if (ih < 0) return -1;
                        vm->heap[ih].length = sz[1];
                        if (leaf_kind == OBJ_STRING_ARRAY || leaf_kind == OBJ_REF_ARRAY) {
                            if (leaf_kind == OBJ_REF_ARRAY) {
                                vm->heap[ih].elem_kind = OBJ_INSTANCE;
                                vm->heap[ih].elem_cls =
                                    vm_dup_str(vm->heap[outer_h].elem_cls);
                                if (!vm->heap[ih].elem_cls) {
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return -1;
                                }
                            }
                            vm->heap[ih].refs =
                                malloc((size_t)(sz[1] > 0 ? sz[1] : 1) * sizeof(int32_t));
                            if (!vm->heap[ih].refs) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return -1;
                            }
                            for (int32_t j = 0; j < sz[1]; j++)
                                vm->heap[ih].refs[j] = -1;
                        } else if (leaf_kind == OBJ_LONG_ARRAY) {
                            vm->heap[ih].longs =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(int64_t));
                            if (!vm->heap[ih].longs) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return -1;
                            }
                        } else if (leaf_kind == OBJ_FLOAT_ARRAY) {
                            vm->heap[ih].floats =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(float));
                            if (!vm->heap[ih].floats) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return -1;
                            }
                        } else if (leaf_kind == OBJ_DOUBLE_ARRAY) {
                            vm->heap[ih].doubles =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(double));
                            if (!vm->heap[ih].doubles) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return -1;
                            }
                        } else {
                            vm->heap[ih].ints =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(int32_t));
                            if (!vm->heap[ih].ints) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return -1;
                            }
                        }
                        vm->heap[outer_h].refs[i] = ih;
                    }
                    f->sp -= 2;
                    f->stack[f->sp++] = v_ref(outer_h);
                    break;
                }
                /* 三维：外层 elem_cls 存完整组件二进制名（如 [[I / [[LFoo;） */
                vm->heap[outer_h].elem_kind = OBJ_REF_ARRAY;
                vm->heap[outer_h].elem_cls = vm_dup_str(cls_name + 1);
                if (!vm->heap[outer_h].elem_cls) {
                    free(leaf_cls);
                    fprintf(stderr, "csgv: out of memory\n");
                    return -1;
                }
                if (dimensions == 1) {
                    for (int32_t i = 0; i < sz[0]; i++)
                        vm->heap[outer_h].refs[i] = -1;
                    free(leaf_cls);
                    f->sp -= 1;
                    f->stack[f->sp++] = v_ref(outer_h);
                    break;
                }
                for (int32_t i = 0; i < sz[0]; i++) {
                    int mh = heap_alloc(vm, OBJ_REF_ARRAY);
                    if (mh < 0) {
                        free(leaf_cls);
                        return -1;
                    }
                    vm->heap[mh].length = sz[1];
                    vm->heap[mh].elem_kind = (uint8_t)leaf_kind;
                    if (leaf_kind == OBJ_REF_ARRAY) {
                        vm->heap[mh].elem_cls = vm_dup_str(leaf_cls);
                        if (!vm->heap[mh].elem_cls) {
                            free(leaf_cls);
                            fprintf(stderr, "csgv: out of memory\n");
                            return -1;
                        }
                    }
                    vm->heap[mh].refs =
                        malloc((size_t)(sz[1] > 0 ? sz[1] : 1) * sizeof(int32_t));
                    if (!vm->heap[mh].refs) {
                        free(leaf_cls);
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                    if (dimensions == 2) {
                        for (int32_t j = 0; j < sz[1]; j++)
                            vm->heap[mh].refs[j] = -1;
                    } else {
                        for (int32_t j = 0; j < sz[1]; j++) {
                            int ih = heap_alloc(vm, leaf_kind);
                            if (ih < 0) {
                                free(leaf_cls);
                                return -1;
                            }
                            vm->heap[ih].length = sz[2];
                            if (leaf_kind == OBJ_STRING_ARRAY ||
                                leaf_kind == OBJ_REF_ARRAY) {
                                if (leaf_kind == OBJ_REF_ARRAY) {
                                    vm->heap[ih].elem_kind = OBJ_INSTANCE;
                                    vm->heap[ih].elem_cls = vm_dup_str(leaf_cls);
                                    if (!vm->heap[ih].elem_cls) {
                                        free(leaf_cls);
                                        fprintf(stderr, "csgv: out of memory\n");
                                        return -1;
                                    }
                                }
                                vm->heap[ih].refs =
                                    malloc((size_t)(sz[2] > 0 ? sz[2] : 1) *
                                           sizeof(int32_t));
                                if (!vm->heap[ih].refs) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return -1;
                                }
                                for (int32_t k = 0; k < sz[2]; k++)
                                    vm->heap[ih].refs[k] = -1;
                            } else if (leaf_kind == OBJ_LONG_ARRAY) {
                                vm->heap[ih].longs =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(int64_t));
                                if (!vm->heap[ih].longs) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return -1;
                                }
                            } else if (leaf_kind == OBJ_FLOAT_ARRAY) {
                                vm->heap[ih].floats =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(float));
                                if (!vm->heap[ih].floats) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return -1;
                                }
                            } else if (leaf_kind == OBJ_DOUBLE_ARRAY) {
                                vm->heap[ih].doubles =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(double));
                                if (!vm->heap[ih].doubles) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return -1;
                                }
                            } else {
                                vm->heap[ih].ints =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(int32_t));
                                if (!vm->heap[ih].ints) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return -1;
                                }
                            }
                            vm->heap[mh].refs[j] = ih;
                        }
                    }
                    vm->heap[outer_h].refs[i] = mh;
                }
                free(leaf_cls);
                f->sp -= (int)dimensions;
                f->stack[f->sp++] = v_ref(outer_h);
                break;
            }
            case 0xbd: { /* anewarray：String 或任意引用组件类 */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return -1;
                uint16_t cls = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *cls_name = NULL;
                if (cls > 0 && cls < f->clazz->cp_count && f->clazz->cp[cls].tag == 7) {
                    cls_name = cf_utf8(f->clazz, f->clazz->cp[cls].u.class_ref.name_index);
                }
                if (!cls_name || cls_name[0] == '[') {
                    fprintf(stderr, "csgv: unsupported array class %s\n",
                            cls_name ? cls_name : "?");
                    return -1;
                }
                int32_t len;
                if (value_as_int(&f->stack[f->sp - 1], &len)) return -1;
                if (len < 0) {
                    fprintf(stderr, "csgv: negative array size: %d\n", len);
                    return -1;
                }
                int is_string = strcmp(cls_name, "java/lang/String") == 0;
                int h = heap_alloc(vm, is_string ? OBJ_STRING_ARRAY : OBJ_REF_ARRAY);
                if (h < 0) return -1;
                vm->heap[h].length = len;
                if (!is_string) {
                    vm->heap[h].elem_kind = OBJ_INSTANCE;
                    vm->heap[h].elem_cls = vm_dup_str(cls_name);
                    if (!vm->heap[h].elem_cls) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return -1;
                    }
                }
                vm->heap[h].refs = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
                if (!vm->heap[h].refs) {
                    fprintf(stderr, "csgv: out of memory\n");
                    return -1;
                }
                for (int32_t i = 0; i < len; i++) vm->heap[h].refs[i] = -1;
                f->sp--;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xbe: { /* arraylength */
                if (f->sp < 1) return -1;
                Value av = f->stack[f->sp - 1];
                if (av.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return -1;
                    break;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o || (!obj_is_prim_array(o->kind) && !obj_is_ref_array(o->kind))) {
                    fprintf(stderr, "csgv: arraylength on non-array value\n");
                    return -1;
                }
                f->stack[f->sp - 1] = v_int(o->length);
                break;
            }
            case 0xc6: /* ifnull */
            case 0xc7: { /* ifnonnull */
                if (f->pc + 2 > f->code_len) return -1;
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 1) return -1;
                Value v = f->stack[--f->sp];
                int is_null = (v.kind == VAL_NULL);
                if ((op == 0xc6 && is_null) || (op == 0xc7 && !is_null)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return -1;
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0xc2: { /* monitorenter */
                if (f->sp < 1) return -1;
                Value v = f->stack[--f->sp];
                if (monitor_enter_ref(vm, v, at) != 0) return -1;
                break;
            }
            case 0xc3: { /* monitorexit */
                if (f->sp < 1) return -1;
                Value v = f->stack[--f->sp];
                if (monitor_exit_ref(vm, v, at) != 0) return -1;
                break;
            }
            case 0xc0: { /* checkcast */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *target = cp_class_utf8(f->clazz, idx);
                if (!target) {
                    fprintf(stderr, "csgv: bad checkcast constant\n");
                    return -1;
                }
                Value *top = &f->stack[f->sp - 1];
                if (top->kind == VAL_NULL) break;
                if (!value_instanceof(vm, top, target)) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassCastException"), at) != 0) return -1;
                    break;
                }
                break;
            }
            case 0xbf: { /* athrow */
                if (f->sp < 1) return -1;
                Value exc = f->stack[--f->sp];
                if (exc.kind != VAL_REF && exc.kind != VAL_NULL) return -1;
                if (throw_exception_at(vm, exc, at) != 0) return -1;
                break;
            }
            case 0xc1: { /* instanceof */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *target = cp_class_utf8(f->clazz, idx);
                if (!target) {
                    fprintf(stderr, "csgv: bad instanceof constant\n");
                    return -1;
                }
                Value val = f->stack[--f->sp];
                int yes = value_instanceof(vm, &val, target);
                f->stack[f->sp++] = v_int(yes ? 1 : 0);
                break;
            }
            default:
                fprintf(stderr, "csgv: unsupported opcode 0x%02x at %u\n", op, at);
                return -1;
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
            vm->heap[h].length = 0;
            if (kind == OBJ_LONG_ARRAY) {
                vm->heap[h].longs = calloc(1, sizeof(int64_t));
                if (!vm->heap[h].longs) {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            } else if (kind == OBJ_FLOAT_ARRAY) {
                vm->heap[h].floats = calloc(1, sizeof(float));
                if (!vm->heap[h].floats) {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            } else if (kind == OBJ_DOUBLE_ARRAY) {
                vm->heap[h].doubles = calloc(1, sizeof(double));
                if (!vm->heap[h].doubles) {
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
    LoadedClass *main_lc = entry_is_path ? cl_load_file(loader, entry)
                                         : cl_load(loader, entry);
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
    vm.loader = loader;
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

    int rc = execute(&vm);
    for (int i = 0; i < vm.frame_count; i++)
        frame_release(&vm.frames[i]);
    vm.frame_count = 0;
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
