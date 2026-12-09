#include "vm.h"
#include "classfile.h"
#include "csg.h"
#include "loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STACK_CAP 256
#define LOCALS_CAP 256
#define FRAME_CAP 64
#define HEAP_CAP 512

typedef enum {
    VAL_INT = 0,
    VAL_REF = 1,
    VAL_NULL = 2
} ValueKind;

typedef struct {
    uint8_t kind;
    int32_t data;
} Value;

static Value v_int(int32_t x) {
    Value v;
    v.kind = VAL_INT;
    v.data = x;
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
    Value locals[LOCALS_CAP];  /* 局部变量表 */
    Value stack[STACK_CAP];    /* 操作数栈 */
    int sp;                    /* 操作数栈顶下标 */
    const MethodInfo *method;  /* 当前正在执行的方法元信息 */
    ClassFile *clazz;          /* 当前方法所属类 */
    const uint8_t *code;       /* 方法字节码起始指针 */
    uint32_t code_len;         /* 字节码长度 */
    uint32_t pc;               /* 程序计数器 */
} Frame;

typedef enum {
    OBJ_FREE = 0,
    OBJ_STRING,
    OBJ_INT_ARRAY,
    OBJ_STRING_ARRAY,
    OBJ_INSTANCE
} ObjKind;

typedef struct {
    uint8_t kind;
    uint16_t cp_index;    /* OBJ_STRING 的常量池下标，用于去重 */
    const char *text;     /* OBJ_STRING 的文本 */
    int32_t length;       /* 数组长度 */
    int32_t *ints;        /* OBJ_INT_ARRAY 的元素 */
    int32_t *refs;        /* OBJ_STRING_ARRAY 的元素：字符串句柄，-1 表示 null */
    LoadedClass *inst_class; /* OBJ_INSTANCE 所属类 */
    ClValue *slots;       /* OBJ_INSTANCE 非 static 字段槽 */
    int slot_count;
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
        free(vm->heap[i].ints);
        free(vm->heap[i].refs);
        free(vm->heap[i].slots);
        vm->heap[i].ints = NULL;
        vm->heap[i].refs = NULL;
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

static const char *value_as_string(Vm *vm, const Value *v) {
    if (v->kind == VAL_NULL) return "null";
    if (v->kind == VAL_REF) {
        Obj *o = heap_get(vm, v->data);
        if (o && o->kind == OBJ_STRING) return o->text ? o->text : "";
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
    /* 按文本去重，避免多类常量池下标碰撞 */
    for (int i = 0; i < vm->heap_count; i++) {
        if (vm->heap[i].kind == OBJ_STRING && vm->heap[i].text &&
            strcmp(vm->heap[i].text, text) == 0) {
            return i;
        }
    }
    int handle = heap_alloc(vm, OBJ_STRING);
    if (handle < 0) return -1;
    vm->heap[handle].cp_index = cp_index;
    vm->heap[handle].text = text;
    return handle;
}

/* 取数组对象并校验类型：null、非数组、元素类型不符分别报错 */
static Obj *array_of(Vm *vm, const Value *v, ObjKind want, const char *what) {
    if (v->kind == VAL_NULL) {
        fprintf(stderr, "csgv: null array reference in %s\n", what);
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

static int desc_arg_count(const char *d) {
    int count = 0;
    const char *p = d ? strchr(d, '(') : NULL;
    if (!p) return 0;
    p++;
    while (*p && *p != ')') {
        while (*p == '[') p++;
        if (*p == 'L') {
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
        } else if (*p) {
            p++;
        }
        count++;
    }
    return count;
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

static int binary_int(Frame *f, uint8_t op) {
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
                fprintf(stderr, "csgv: arithmetic exception: / by zero\n");
                return -1;
            }
            r = (a == INT32_MIN && b == -1) ? INT32_MIN : a / b;
            break;
        case 0x70:
            if (b == 0) {
                fprintf(stderr, "csgv: arithmetic exception: / by zero\n");
                return -1;
            }
            r = (a == INT32_MIN && b == -1) ? 0 : a % b;
            break;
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
        if (cf->fields[i].access_flags & ACC_STATIC) slot++;
    }
    return field_is_static(cf, field_index) ? slot : -1;
}

static int instance_slot_index(const ClassFile *cf, int field_index) {
    if (!cf || field_index < 0) return -1;
    if (field_is_static(cf, field_index)) return -1;
    int slot = 0;
    for (uint16_t i = 0; (int)i < field_index; i++) {
        if (!(cf->fields[i].access_flags & ACC_STATIC)) slot++;
    }
    return slot;
}

static int count_instance_fields(const ClassFile *cf) {
    int n = 0;
    if (!cf) return 0;
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        if (!(cf->fields[i].access_flags & ACC_STATIC)) n++;
    }
    return n;
}

static int init_instance_slots(Obj *o, const ClassFile *cf) {
    int n = count_instance_fields(cf);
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
    for (uint16_t fi = 0; fi < cf->fields_count; fi++) {
        if (cf->fields[fi].access_flags & ACC_STATIC) continue;
        int si = instance_slot_index(cf, (int)fi);
        const char *desc = cf_utf8(cf, cf->fields[fi].desc_index);
        if (desc && (desc[0] == 'L' || desc[0] == '[')) {
            o->slots[si].kind = VAL_NULL;
            o->slots[si].data = 0;
        }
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

static int prepare_statics(LoadedClass *lc) {
    if (!lc) return -1;
    if (lc->statics) return 0;
    int nstatic = 0;
    for (uint16_t i = 0; i < lc->cf.fields_count; i++) {
        if (lc->cf.fields[i].access_flags & ACC_STATIC) nstatic++;
    }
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
        if (desc && (desc[0] == 'L' || desc[0] == '[')) {
            lc->statics[si].kind = VAL_NULL;
            lc->statics[si].data = 0;
        }
    }
    return 0;
}

/* ldc / ldc_w 共用：把常量池项压栈（int 常量或 String 引用） */
static int push_ldc(Vm *vm, Frame *f, uint16_t idx) {
    if (idx == 0 || idx >= f->clazz->cp_count) return -1;
    CpEntry *e = &f->clazz->cp[idx];
    if (e->tag == 3) {
        f->stack[f->sp++] =
            v_int((int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
        return 0;
    }
    if (e->tag == 8) {
        int handle = intern_string(vm, f->clazz, idx);
        if (handle < 0) return -1;
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    fprintf(stderr, "csgv: unsupported ldc constant (tag %d)\n", e->tag);
    return -1;
}

static int exec_loop(Vm *vm, int min_frames);

static int ensure_initialized(Vm *vm, LoadedClass *lc) {
    if (!vm || !lc) return -1;
    if (lc->init_state == CL_INIT_DONE) return 0;
    if (lc->init_state == CL_INIT_BUSY) return 0; /* 再入：用默认值 */

    if (prepare_statics(lc) != 0) return -1;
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
        nf.method = clinit;
        nf.clazz = &lc->cf;
        nf.code = clinit->code;
        nf.code_len = clinit->code_len;
        nf.pc = 0;
        nf.sp = 0;
        vm->frames[vm->frame_count++] = nf;
        if (exec_loop(vm, base) != 0) return -1;
    }

    lc->init_state = CL_INIT_DONE;
    return 0;
}

static int execute(Vm *vm) {
    return exec_loop(vm, 0);
}

static int exec_loop(Vm *vm, int min_frames) {
    for (;;) {
        if (vm->frame_count <= min_frames) return 0;
        Frame *f = &vm->frames[vm->frame_count - 1];
        if (f->sp < 0 || f->sp > STACK_CAP) {
            fprintf(stderr, "csgv: operand stack overflow\n");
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
            case 0x15: /* iload */
            case 0x19: { /* aload */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= LOCALS_CAP) return -1;
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            case 0x1a: /* iload_0 */
            case 0x1b: /* iload_1 */
            case 0x1c: /* iload_2 */
            case 0x1d: /* iload_3 */
                f->stack[f->sp++] = f->locals[op - 0x1a];
                break;
            case 0x2a: /* aload_0 */
            case 0x2b: /* aload_1 */
            case 0x2c: /* aload_2 */
            case 0x2d: /* aload_3 */
                f->stack[f->sp++] = f->locals[op - 0x2a];
                break;
            case 0x2e: /* iaload */
            case 0x32: { /* aaload */
                if (f->sp < 2) return -1;
                Value iv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int32_t index;
                if (value_as_int(&iv, &index)) return -1;
                int want_int = (op == 0x2e);
                Obj *o = array_of(vm, &av, want_int ? OBJ_INT_ARRAY : OBJ_STRING_ARRAY,
                                  want_int ? "iaload" : "aaload");
                if (!o) return -1;
                if (index < 0 || index >= o->length) {
                    fprintf(stderr, "csgv: array index out of bounds: %d (length %d)\n",
                            index, o->length);
                    return -1;
                }
                if (want_int) {
                    f->stack[f->sp++] = v_int(o->ints[index]);
                } else {
                    int32_t handle = o->refs[index];
                    f->stack[f->sp++] = handle < 0 ? v_null() : v_ref(handle);
                }
                break;
            }
            case 0x36: /* istore */
            case 0x3a: { /* astore */
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= LOCALS_CAP || f->sp < 1) return -1;
                f->locals[index] = f->stack[--f->sp];
                break;
            }
            case 0x3b: /* istore_0 */
            case 0x3c: /* istore_1 */
            case 0x3d: /* istore_2 */
            case 0x3e: /* istore_3 */
                f->locals[op - 0x3b] = f->stack[--f->sp];
                break;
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
                if (index >= LOCALS_CAP) return -1;
                int32_t cur;
                if (value_as_int(&f->locals[index], &cur)) return -1;
                f->locals[index] = v_int(cur + delta);
                break;
            }
            case 0x4f: /* iastore */
            case 0x53: { /* aastore */
                if (f->sp < 3) return -1;
                Value val = f->stack[--f->sp];
                Value iv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int32_t index;
                if (value_as_int(&iv, &index)) return -1;
                int want_int = (op == 0x4f);
                Obj *o = array_of(vm, &av, want_int ? OBJ_INT_ARRAY : OBJ_STRING_ARRAY,
                                  want_int ? "iastore" : "aastore");
                if (!o) return -1;
                if (index < 0 || index >= o->length) {
                    fprintf(stderr, "csgv: array index out of bounds: %d (length %d)\n",
                            index, o->length);
                    return -1;
                }
                if (want_int) {
                    int32_t x;
                    if (value_as_int(&val, &x)) return -1;
                    o->ints[index] = x;
                } else if (val.kind == VAL_NULL) {
                    o->refs[index] = -1;
                } else {
                    Obj *so = heap_get(vm, val.data);
                    if (!so || so->kind != OBJ_STRING) {
                        fprintf(stderr, "csgv: aastore requires a String element\n");
                        return -1;
                    }
                    o->refs[index] = val.data;
                }
                break;
            }
            case 0x60: /* iadd */
            case 0x64: /* isub */
            case 0x68: /* imul */
            case 0x6c: /* idiv */
            case 0x70: /* irem */
                if (binary_int(f, op) != 0) return -1;
                break;
            case 0x74: { /* ineg */
                if (f->sp < 1) return -1;
                int32_t x;
                if (value_as_int(&f->stack[f->sp - 1], &x)) return -1;
                f->stack[f->sp - 1] = v_int((int32_t)(0u - (uint32_t)x));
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
                if (vm->frame_count == 1) return 0;
                vm->frame_count--;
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
                if (strcmp(owner, "java/lang/System") == 0 && strcmp(name, "out") == 0) {
                    f->stack[f->sp++] = v_null();
                    break;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                int fi = find_field_index(&lc->cf, name);
                if (fi < 0 || !field_is_static(&lc->cf, fi) || !lc->statics) {
                    fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                    return -1;
                }
                int ss = static_slot_index(&lc->cf, fi);
                if (ss < 0) return -1;
                ClValue *sv = &lc->statics[ss];
                if (sv->kind == VAL_INT) f->stack[f->sp++] = v_int(sv->data);
                else if (sv->kind == VAL_REF) f->stack[f->sp++] = v_ref(sv->data);
                else f->stack[f->sp++] = v_null();
                break;
            }
            case 0xb3: { /* putstatic */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 1) return -1;
                Value val = f->stack[--f->sp];
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad putstatic constant\n");
                    return -1;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                int fi = find_field_index(&lc->cf, name);
                if (fi < 0 || !field_is_static(&lc->cf, fi) || !lc->statics) {
                    fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                    return -1;
                }
                int ss = static_slot_index(&lc->cf, fi);
                if (ss < 0) return -1;
                lc->statics[ss].kind = val.kind;
                lc->statics[ss].data = val.data;
                break;
            }
            case 0xb4: { /* getfield */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                Value recv = f->stack[--f->sp];
                Obj *inst = instance_of(vm, &recv, "getfield");
                if (!inst || !inst->inst_class) return -1;
                int fi = find_field_index(&inst->inst_class->cf, name);
                if (fi < 0 || field_is_static(&inst->inst_class->cf, fi)) {
                    fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                    return -1;
                }
                int si = instance_slot_index(&inst->inst_class->cf, fi);
                if (si < 0 || !inst->slots) return -1;
                ClValue *sv = &inst->slots[si];
                if (sv->kind == VAL_INT) f->stack[f->sp++] = v_int(sv->data);
                else if (sv->kind == VAL_REF) f->stack[f->sp++] = v_ref(sv->data);
                else f->stack[f->sp++] = v_null();
                break;
            }
            case 0xb5: { /* putfield */
                if (f->pc + 2 > f->code_len || f->sp < 2 || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                Value val = f->stack[--f->sp];
                Value recv = f->stack[--f->sp];
                Obj *inst = instance_of(vm, &recv, "putfield");
                if (!inst || !inst->inst_class) return -1;
                int fi = find_field_index(&inst->inst_class->cf, name);
                if (fi < 0 || field_is_static(&inst->inst_class->cf, fi)) {
                    fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                    return -1;
                }
                int si = instance_slot_index(&inst->inst_class->cf, fi);
                if (si < 0 || !inst->slots) return -1;
                inst->slots[si].kind = val.kind;
                inst->slots[si].data = val.data;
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
                if (strcmp(name, "println") == 0) {
                    if (f->sp < 2) return -1;
                    Value value = f->stack[--f->sp];
                    f->sp--;
                    if (desc && strstr(desc, "Ljava/lang/String;")) {
                        const char *text = value_as_string(vm, &value);
                        if (!text) return -1;
                        printf("%s\n", text);
                    } else {
                        int32_t x;
                        if (value_as_int(&value, &x)) return -1;
                        if (desc && strstr(desc, "(Z)")) printf("%s\n", x ? "true" : "false");
                        else printf("%d\n", x);
                    }
                    break;
                }
                if (!desc || !owner || !vm->loader) return -1;
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                const MethodInfo *callee = cf_find_method(&lc->cf, name, desc);
                if (!callee || !callee->code) {
                    fprintf(stderr, "csgv: unknown virtual method %s.%s\n",
                            owner, name);
                    return -1;
                }
                if (callee->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokevirtual on static method %s.%s\n",
                            owner, name);
                    return -1;
                }
                int argc = desc_arg_count(desc);
                if (f->sp < argc + 1) return -1;
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                memset(&nf, 0, sizeof(nf));
                for (int i = argc - 1; i >= 0; i--) nf.locals[i + 1] = f->stack[--f->sp];
                nf.locals[0] = f->stack[--f->sp];
                nf.sp = 0;
                nf.method = callee;
                nf.clazz = &lc->cf;
                nf.code = callee->code;
                nf.code_len = callee->code_len;
                nf.pc = 0;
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
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "<init>") == 0) {
                    if (f->sp < 1) return -1;
                    f->sp--; /* 丢弃未构造接收者 */
                    break;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return -1;
                if (ensure_initialized(vm, lc) != 0) return -1;
                const MethodInfo *callee = cf_find_method(&lc->cf, name, desc);
                if (!callee || !callee->code) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return -1;
                }
                int argc = desc_arg_count(desc);
                if (f->sp < argc + 1) return -1;
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                memset(&nf, 0, sizeof(nf));
                for (int i = argc - 1; i >= 0; i--) nf.locals[i + 1] = f->stack[--f->sp];
                nf.locals[0] = f->stack[--f->sp];
                nf.sp = 0;
                nf.method = callee;
                nf.clazz = &lc->cf;
                nf.code = callee->code;
                nf.code_len = callee->code_len;
                nf.pc = 0;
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
                const MethodInfo *callee = cf_find_method(&lc->cf, name, desc);
                if (!callee || !callee->code) {
                    fprintf(stderr, "csgv: unknown static method %s.%s\n",
                            owner, name);
                    return -1;
                }
                int argc = desc_arg_count(desc);
                if (f->sp < argc) return -1;
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return -1;
                }
                Frame nf;
                memset(&nf, 0, sizeof(nf));
                for (int i = argc - 1; i >= 0; i--) nf.locals[i] = f->stack[--f->sp];
                nf.sp = 0;
                nf.method = callee;
                nf.clazz = &lc->cf;
                nf.code = callee->code;
                nf.code_len = callee->code_len;
                nf.pc = 0;
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xac:   /* ireturn */
            case 0xb0: { /* areturn：返回引用，javac 用于返回 String/对象的方法 */
                if (f->sp < 1) return -1;
                Value value = f->stack[--f->sp];
                if (vm->frame_count == 1) {
                    if (op == 0xb0) printf("Result: <reference>\n");
                    else if (value.kind == VAL_INT) printf("Result: %d\n", value.data);
                    else printf("Result: <reference>\n");
                    return 0;
                }
                vm->frame_count--;
                Frame *caller = &vm->frames[vm->frame_count - 1];
                caller->stack[caller->sp++] = value;
                break;
            }
            case 0x57: /* pop */
                if (f->sp < 1) return -1;
                f->sp--;
                break;
            case 0x58: /* pop2：本 VM 没有 long/double，等价于连弹两个 */
                if (f->sp < 2) return -1;
                f->sp -= 2;
                break;
            case 0x59: { /* dup */
                if (f->sp < 1) return -1;
                if (f->sp >= STACK_CAP) return -1;
                f->stack[f->sp] = f->stack[f->sp - 1];
                f->sp++;
                break;
            }
            case 0x5a: { /* dup_x1 */
                if (f->sp < 2 || f->sp >= STACK_CAP) return -1;
                Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = v1;
                f->stack[f->sp - 1] = v2;
                f->stack[f->sp++] = v1;
                break;
            }
            case 0x5b: { /* dup_x2 */
                if (f->sp < 3 || f->sp >= STACK_CAP) return -1;
                Value v1 = f->stack[f->sp - 1];
                f->stack[f->sp - 1] = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = f->stack[f->sp - 3];
                f->stack[f->sp - 3] = v1;
                f->stack[f->sp++] = v1;
                break;
            }
            case 0x5c: { /* dup2 */
                if (f->sp < 2 || f->sp + 2 > STACK_CAP) return -1;
                f->stack[f->sp] = f->stack[f->sp - 2];
                f->stack[f->sp + 1] = f->stack[f->sp - 1];
                f->sp += 2;
                break;
            }
            case 0x5d: { /* dup2_x1 */
                if (f->sp < 3 || f->sp + 2 > STACK_CAP) return -1;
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
                if (f->sp < 4 || f->sp + 2 > STACK_CAP) return -1;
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
                if (init_instance_slots(&vm->heap[h], &lc->cf) != 0) return -1;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xbc: { /* newarray：只支持 int 元素（atype 10） */
                if (f->pc + 1 > f->code_len || f->sp < 1) return -1;
                uint8_t atype = f->code[f->pc++];
                int32_t len;
                if (value_as_int(&f->stack[f->sp - 1], &len)) return -1;
                if (atype != 10) {
                    fprintf(stderr, "csgv: unsupported array element type %u\n", atype);
                    return -1;
                }
                if (len < 0) {
                    fprintf(stderr, "csgv: negative array size: %d\n", len);
                    return -1;
                }
                int h = heap_alloc(vm, OBJ_INT_ARRAY);
                if (h < 0) return -1;
                vm->heap[h].length = len;
                vm->heap[h].ints = calloc((size_t)(len > 0 ? len : 1), sizeof(int32_t));
                if (!vm->heap[h].ints) {
                    fprintf(stderr, "csgv: out of memory\n");
                    return -1;
                }
                f->sp--;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xbd: { /* anewarray：只支持 String 元素 */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return -1;
                uint16_t cls = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *cls_name = NULL;
                if (cls > 0 && cls < f->clazz->cp_count && f->clazz->cp[cls].tag == 7) {
                    cls_name = cf_utf8(f->clazz, f->clazz->cp[cls].u.class_ref.name_index);
                }
                if (!cls_name || strcmp(cls_name, "java/lang/String") != 0) {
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
                int h = heap_alloc(vm, OBJ_STRING_ARRAY);
                if (h < 0) return -1;
                vm->heap[h].length = len;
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
                    fprintf(stderr, "csgv: null array reference in arraylength\n");
                    return -1;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o || (o->kind != OBJ_INT_ARRAY && o->kind != OBJ_STRING_ARRAY)) {
                    fprintf(stderr, "csgv: arraylength on non-array value\n");
                    return -1;
                }
                f->stack[f->sp - 1] = v_int(o->length);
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
    while (*p && *p != ')' && slot < LOCALS_CAP) {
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
            ObjKind kind = elem == 'I' ? OBJ_INT_ARRAY : OBJ_STRING_ARRAY;
            int h = heap_alloc(vm, kind);
            if (h < 0) { f->locals[slot++] = v_null(); continue; }
            vm->heap[h].length = 0;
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

int vm_run_class(const char *classpath, const char *entry, int trace) {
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
    root->method = m;
    root->clazz = &main_lc->cf;
    root->code = m->code;
    root->code_len = m->code_len;
    root->pc = 0;
    root->sp = 0;
    vm.frame_count = 1;
    init_root_params(&vm, root, m, &main_lc->cf);

    int rc = execute(&vm);
    heap_release(&vm);
    cl_free(loader);
    return rc;
}
