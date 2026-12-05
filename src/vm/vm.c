#include "vm.h"
#include "classfile.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STACK_CAP 256
#define LOCALS_CAP 256
#define FRAME_CAP 64
#define STRING_CAP 128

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
    const uint8_t *code;
    uint32_t code_len;
    uint32_t pc;
} Frame;

typedef struct {
    ClassFile *cf;
    Frame frames[FRAME_CAP];
    int frame_count;
    int trace;
    struct {
        uint16_t cp_index;
        const char *text;
    } strings[STRING_CAP];
    int string_count;
} Vm;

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
    if (v->kind == VAL_REF && v->data >= 0 && v->data < vm->string_count) {
        return vm->strings[v->data].text;
    }
    fprintf(stderr, "csgv: invalid reference value\n");
    return NULL;
}

static int intern_string(Vm *vm, uint16_t cp_index) {
    for (int i = 0; i < vm->string_count; i++) {
        if (vm->strings[i].cp_index == cp_index) return i;
    }
    if (vm->string_count >= STRING_CAP) return -1;
    if (cp_index == 0 || cp_index >= vm->cf->cp_count) return -1;
    CpEntry *e = &vm->cf->cp[cp_index];
    if (e->tag != 8) return -1;
    const char *text = cf_utf8(vm->cf, e->u.class_ref.name_index);
    if (!text) return -1;
    int handle = vm->string_count++;
    vm->strings[handle].cp_index = cp_index;
    vm->strings[handle].text = text;
    return handle;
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
                if (f->pc + 1 > f->code_len) return -1;
                uint16_t idx = f->code[f->pc++];
                if (idx == 0 || idx >= vm->cf->cp_count) return -1;
                CpEntry *e = &vm->cf->cp[idx];
                if (e->tag == 3) {
                    f->stack[f->sp++] =
                        v_int((int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
                } else if (e->tag == 8) {
                    int handle = intern_string(vm, idx);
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
                if (f->pc + 2 > f->code_len) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *name = ref_name(vm->cf, idx);
                if (!name || strcmp(name, "out") != 0) {
                    fprintf(stderr, "csgv: unsupported static field %s\n", name ? name : "?");
                    return -1;
                }
                f->stack[f->sp++] = v_null();
                break;
            }
            case 0xb6: {
                if (f->pc + 2 > f->code_len) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(vm->cf, idx, &desc);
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
                if (f->pc + 2 > f->code_len) return -1;
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(vm->cf, idx, &desc);
                const MethodInfo *callee = cf_find_method(vm->cf, name, desc);
                if (!callee || !callee->code) {
                    fprintf(stderr, "csgv: unknown static method %s\n", name ? name : "?");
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

int vm_run_class(const char *class_path, int trace) {
    size_t len = 0;
    uint8_t *data = read_file(class_path, &len);
    if (!data) return -1;

    ClassFile cf;
    if (cf_read(data, len, &cf) != 0) {
        fprintf(stderr, "csgv: invalid class file: %s\n", class_path);
        free(data);
        return -1;
    }

    const MethodInfo *m = cf_find_method_named(&cf, "main");
    if (!m || !m->code) {
        fprintf(stderr, "csgv: no main method in %s\n", class_path);
        cf_free(&cf);
        free(data);
        return -1;
    }

    Vm vm;
    memset(&vm, 0, sizeof(vm));
    vm.cf = &cf;
    vm.trace = trace;
    Frame *root = &vm.frames[0];
    root->method = m;
    root->code = m->code;
    root->code_len = m->code_len;
    root->pc = 0;
    root->sp = 0;
    vm.frame_count = 1;

    int rc = execute(&vm);
    cf_free(&cf);
    free(data);
    return rc;
}
