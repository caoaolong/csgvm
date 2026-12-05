#include "vm.h"
#include "classfile.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STACK_CAP 256
#define LOCALS_CAP 256

static const char *ref_name(ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 9 && e->tag != 10 && e->tag != 11) return NULL;
    uint16_t ni = e->u.ref.name_and_type_index;
    if (ni == 0 || ni >= cf->cp_count) return NULL;
    CpEntry *nat = &cf->cp[ni];
    if (nat->tag != 12) return NULL;
    return cf_utf8(cf, nat->u.nat.name_index);
}

static int execute(ClassFile *cf, const MethodInfo *m, int trace) {
    int32_t stack[STACK_CAP];
    int32_t locals[LOCALS_CAP];
    for (int i = 0; i < LOCALS_CAP; i++) locals[i] = 0;

    const uint8_t *code = m->code;
    uint32_t n = m->code_len;
    uint32_t pc = 0;
    int sp = 0;

    for (;;) {
        if (pc >= n) {
            fprintf(stderr, "csgv: method fell off the end\n");
            return -1;
        }
        uint32_t at = pc;
        uint8_t op = code[pc++];
        if (trace) printf("[%04u] op=0x%02x sp=%d\n", at, op, sp);

        switch (op) {
            case 0x00:
                break;
            case 0x02:
                stack[sp++] = -1;
                break;
            case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
                stack[sp++] = (int32_t)(op - 0x03);
                break;
            case 0x10:
                if (pc + 1 > n) return -1;
                stack[sp++] = (int8_t)code[pc++];
                break;
            case 0x11:
                if (pc + 2 > n) return -1;
                stack[sp++] = (int16_t)rd_u2(code + pc);
                pc += 2;
                break;
            case 0x12: {
                if (pc + 1 > n) return -1;
                uint16_t idx = code[pc++];
                if (idx == 0 || idx >= cf->cp_count) return -1;
                CpEntry *e = &cf->cp[idx];
                if (e->tag == 3) {
                    stack[sp++] = (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo);
                } else if (e->tag == 8) {
                    stack[sp++] = 0;
                } else {
                    fprintf(stderr, "csgv: unsupported ldc constant\n");
                    return -1;
                }
                break;
            }
            case 0x1a: case 0x1b: case 0x1c: case 0x1d:
                stack[sp++] = locals[op - 0x1a];
                break;
            case 0x15: {
                if (pc + 1 > n) return -1;
                uint16_t index = code[pc++];
                if (index >= LOCALS_CAP) return -1;
                stack[sp++] = locals[index];
                break;
            }
            case 0x2a:
                stack[sp++] = 0;
                break;
            case 0x3b: case 0x3c: case 0x3d: case 0x3e:
                locals[op - 0x3b] = stack[--sp];
                break;
            case 0x36: {
                if (pc + 1 > n) return -1;
                uint16_t index = code[pc++];
                if (index >= LOCALS_CAP || sp < 1) return -1;
                locals[index] = stack[--sp];
                break;
            }
            case 0x60: {
                int32_t b = stack[--sp], a = stack[--sp];
                stack[sp++] = a + b;
                break;
            }
            case 0x64: {
                int32_t b = stack[--sp], a = stack[--sp];
                stack[sp++] = a - b;
                break;
            }
            case 0x68: {
                int32_t b = stack[--sp], a = stack[--sp];
                stack[sp++] = a * b;
                break;
            }
            case 0x6c: {
                if (sp < 2) return -1;
                int32_t b = stack[--sp], a = stack[--sp];
                if (b == 0) {
                    fprintf(stderr, "csgv: arithmetic exception: / by zero\n");
                    return -1;
                }
                int32_t r = (a == INT32_MIN && b == -1) ? INT32_MIN : a / b;
                stack[sp++] = r;
                break;
            }
            case 0x70: {
                if (sp < 2) return -1;
                int32_t b = stack[--sp], a = stack[--sp];
                if (b == 0) {
                    fprintf(stderr, "csgv: arithmetic exception: / by zero\n");
                    return -1;
                }
                int32_t r = (a == INT32_MIN && b == -1) ? 0 : a % b;
                stack[sp++] = r;
                break;
            }
            case 0x74: {
                if (sp < 1) return -1;
                stack[sp - 1] = (int32_t)(0u - (uint32_t)stack[sp - 1]);
                break;
            }
            case 0xb2: {
                if (pc + 2 > n) return -1;
                uint16_t idx = rd_u2(code + pc);
                pc += 2;
                const char *name = ref_name(cf, idx);
                if (!name || strcmp(name, "out") != 0) {
                    fprintf(stderr, "csgv: unsupported static field %s\n", name ? name : "?");
                    return -1;
                }
                stack[sp++] = 0;
                break;
            }
            case 0xb6: {
                if (pc + 2 > n) return -1;
                uint16_t idx = rd_u2(code + pc);
                pc += 2;
                const char *name = ref_name(cf, idx);
                if (!name || strcmp(name, "println") != 0) {
                    fprintf(stderr, "csgv: unsupported virtual method %s\n", name ? name : "?");
                    return -1;
                }
                int32_t value = stack[--sp];
                sp--;
                printf("%d\n", value);
                break;
            }
            case 0xb7:
                if (pc + 2 > n) return -1;
                pc += 2;
                break;
            case 0xac:
                printf("Result: %d\n", stack[--sp]);
                return 0;
            case 0xb1:
                return 0;
            default:
                fprintf(stderr, "csgv: unsupported opcode 0x%02x at %u\n", op, at);
                return -1;
        }
        if (sp < 0 || sp > STACK_CAP) {
            fprintf(stderr, "csgv: operand stack overflow\n");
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

    int rc = execute(&cf, m, trace);
    cf_free(&cf);
    free(data);
    return rc;
}
