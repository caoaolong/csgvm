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
    Value locals[LOCALS_CAP];
    Value stack[STACK_CAP];
    int sp;
    const MethodInfo *method;
    ClassFile *clazz;     /* 当前方法所属类（常量池解析用） */
    const uint8_t *code;
    uint32_t code_len;
    uint32_t pc;
} Frame;

/* 统一堆：字符串与数组共用一套句柄，句柄是 heap 下标。
   字符串的文本指向常量池，不由堆拥有；数组的缓冲区由堆拥有。 */
typedef enum {
    OBJ_FREE = 0,
    OBJ_STRING,
    OBJ_INT_ARRAY,
    OBJ_STRING_ARRAY
} ObjKind;

typedef struct {
    uint8_t kind;
    uint16_t cp_index;    /* OBJ_STRING 的常量池下标，用于去重 */
    const char *text;     /* OBJ_STRING 的文本 */
    int32_t length;       /* 数组长度 */
    int32_t *ints;        /* OBJ_INT_ARRAY 的元素 */
    int32_t *refs;        /* OBJ_STRING_ARRAY 的元素：字符串句柄，-1 表示 null */
} Obj;

typedef struct {
    ClassLoader *loader;
    Frame frames[FRAME_CAP];
    int frame_count;
    int trace;
    Obj heap[HEAP_CAP];
    int heap_count;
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
        vm->heap[i].ints = NULL;
        vm->heap[i].refs = NULL;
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

static int execute(Vm *vm) {
    for (;;) {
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
            case 0x00:
                break;
            case 0x02:
                f->stack[f->sp++] = v_int(-1);
                break;
            case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
                f->stack[f->sp++] = v_int((int32_t)(op - 0x03));
                break;
            case 0x10:
                if (f->pc + 1 > f->code_len) return -1;
                f->stack[f->sp++] = v_int((int8_t)f->code[f->pc++]);
                break;
            case 0x11:
                if (f->pc + 2 > f->code_len) return -1;
                f->stack[f->sp++] = v_int((int16_t)rd_u2(f->code + f->pc));
                f->pc += 2;
                break;
            case 0x12: {
                if (f->pc + 1 > f->code_len || !f->clazz) return -1;
                uint16_t idx = f->code[f->pc++];
                if (idx == 0 || idx >= f->clazz->cp_count) return -1;
                CpEntry *e = &f->clazz->cp[idx];
                if (e->tag == 3) {
                    f->stack[f->sp++] =
                        v_int((int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
                } else if (e->tag == 8) {
                    int handle = intern_string(vm, f->clazz, idx);
                    if (handle < 0) return -1;
                    f->stack[f->sp++] = v_ref(handle);
                } else {
                    fprintf(stderr, "csgv: unsupported ldc constant\n");
                    return -1;
                }
                break;
            }
            case 0x15: case 0x19: {
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= LOCALS_CAP) return -1;
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            case 0x1a: case 0x1b: case 0x1c: case 0x1d:
                f->stack[f->sp++] = f->locals[op - 0x1a];
                break;
            case 0x2a: case 0x2b: case 0x2c: case 0x2d:
                f->stack[f->sp++] = f->locals[op - 0x2a];
                break;
            case 0x36: case 0x3a: {
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t index = f->code[f->pc++];
                if (index >= LOCALS_CAP || f->sp < 1) return -1;
                f->locals[index] = f->stack[--f->sp];
                break;
            }
            case 0x3b: case 0x3c: case 0x3d: case 0x3e:
                f->locals[op - 0x3b] = f->stack[--f->sp];
                break;
            case 0x4b: case 0x4c: case 0x4d: case 0x4e:
                f->locals[op - 0x4b] = f->stack[--f->sp];
                break;
            case 0x60: case 0x64: case 0x68: case 0x6c: case 0x70:
                if (binary_int(f, op) != 0) return -1;
                break;
            case 0x74: {
                if (f->sp < 1) return -1;
                int32_t x;
                if (value_as_int(&f->stack[f->sp - 1], &x)) return -1;
                f->stack[f->sp - 1] = v_int((int32_t)(0u - (uint32_t)x));
                break;
            }
            case 0xbc: {   /* newarray：只支持 int 元素（atype 10） */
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
            case 0xbd: {   /* anewarray：只支持 String 元素 */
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
            case 0xbe: {   /* arraylength */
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
            case 0x2e:     /* iaload */
            case 0x32: {   /* aaload */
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
            case 0x4f:     /* iastore */
            case 0x53: {   /* aastore */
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
            case 0x99: case 0x9a: {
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
            case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: {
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
            case 0xa7: {
                if (f->pc + 2 > f->code_len) return -1;
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len) return -1;
                f->pc = (uint32_t)target;
                break;
            }
            case 0xb2: {
                if (f->pc + 2 > f->code_len || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                if (!name || strcmp(name, "out") != 0) {
                    fprintf(stderr, "csgv: unsupported static field %s\n", name ? name : "?");
                    return -1;
                }
                f->stack[f->sp++] = v_null();
                break;
            }
            case 0xb6: {
                if (f->pc + 2 > f->code_len || !f->clazz) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                if (!name || strcmp(name, "println") != 0) {
                    fprintf(stderr, "csgv: unsupported virtual method %s\n", name ? name : "?");
                    return -1;
                }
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
            case 0xb7:
                if (f->pc + 2 > f->code_len) return -1;
                f->pc += 2;
                break;
            case 0xb8: {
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
            case 0xac: {
                if (f->sp < 1) return -1;
                Value value = f->stack[--f->sp];
                if (vm->frame_count == 1) {
                    if (value.kind == VAL_INT) printf("Result: %d\n", value.data);
                    else printf("Result: <reference>\n");
                    return 0;
                }
                vm->frame_count--;
                Frame *caller = &vm->frames[vm->frame_count - 1];
                caller->stack[caller->sp++] = value;
                break;
            }
            case 0xb1:
                if (vm->frame_count == 1) return 0;
                vm->frame_count--;
                break;
            default:
                fprintf(stderr, "csgv: unsupported opcode 0x%02x at %u\n", op, at);
                return -1;
        }
    }
}

/* 入口帧的参数没有调用者传值：引用型参数置 null，数值型置 0。
   这样 main(String[] args) 里 args 就是 null，和真实 JVM 一致。 */
static void init_root_params(Frame *f, const MethodInfo *m, ClassFile *cf) {
    const char *desc = cf_utf8(cf, m->desc_index);
    const char *p = desc ? strchr(desc, '(') : NULL;
    if (!p) return;
    p++;
    int slot = 0;
    while (*p && *p != ')' && slot < LOCALS_CAP) {
        int is_ref = 0;
        while (*p == '[') { p++; is_ref = 1; }
        if (*p == 'L') {
            is_ref = 1;
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
        } else if (*p) {
            p++;
        }
        f->locals[slot++] = is_ref ? v_null() : v_int(0);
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

    ClassLoader *loader = cl_create(cp);
    if (!loader) {
        fprintf(stderr, "csgv: cannot create class loader\n");
        return -1;
    }

    /* 路径入口：按文件加载并以 this_class 名缓存；纯类名：走 classpath */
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
    Frame *root = &vm.frames[0];
    root->method = m;
    root->clazz = &main_lc->cf;
    root->code = m->code;
    root->code_len = m->code_len;
    root->pc = 0;
    root->sp = 0;
    vm.frame_count = 1;
    init_root_params(root, m, &main_lc->cf);

    int rc = execute(&vm);
    heap_release(&vm);
    cl_free(loader);
    return rc;
}
