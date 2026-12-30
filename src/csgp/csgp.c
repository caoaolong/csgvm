#include "csgp.h"
#include "classfile.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *flags_string(uint16_t flags, int is_class) {
    static char buf[160];
    buf[0] = 0;
    struct { uint16_t bit; const char *name; } table[] = {
        {0x0001, "public"},
        {0x0002, "private"},
        {0x0004, "protected"},
        {0x0008, "static"},
        {0x0010, "final"},
        {0x0020, is_class ? "super" : "synchronized"},
        {0x0100, is_class ? NULL : "native"},
        {0x0200, is_class ? "interface" : NULL},
        {0x0400, "abstract"}
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (!table[i].name || !(flags & table[i].bit)) continue;
        if (buf[0] && strlen(buf) + strlen(table[i].name) + 2 < sizeof(buf)) strcat(buf, " ");
        if (strlen(buf) + strlen(table[i].name) + 1 < sizeof(buf)) strcat(buf, table[i].name);
    }
    if (!buf[0]) strcpy(buf, "(default)");
    return buf;
}

static void print_type(const char **p) {
    int arrays = 0;
    while (**p == '[') {
        arrays++;
        (*p)++;
    }
    if (**p == 'L') {
        (*p)++;
        const char *start = *p;
        while (**p && **p != ';') (*p)++;
        for (const char *q = start; q < *p; q++) putchar(*q == '/' ? '.' : *q);
        if (**p == ';') (*p)++;
    } else {
        switch (**p) {
            case 'I': printf("int"); break;
            case 'J': printf("long"); break;
            case 'Z': printf("boolean"); break;
            case 'B': printf("byte"); break;
            case 'C': printf("char"); break;
            case 'S': printf("short"); break;
            case 'F': printf("float"); break;
            case 'D': printf("double"); break;
            case 'V': printf("void"); break;
            default: putchar(**p); break;
        }
        (*p)++;
    }
    while (arrays-- > 0) printf("[]");
}

static void print_params(const char *desc) {
    if (!desc || *desc != '(') {
        printf("()");
        return;
    }
    const char *p = desc + 1;
    printf("(");
    int first = 1;
    while (*p && *p != ')') {
        if (!first) printf(", ");
        first = 0;
        print_type(&p);
    }
    printf(")");
}

static void print_return_type(const char *desc) {
    if (!desc) {
        printf("?");
        return;
    }
    const char *p = strchr(desc, ')');
    const char *ret = p ? p + 1 : desc;
    print_type(&ret);
}

static const char *opcode_name(uint8_t op) {
    switch (op) {
        case 0x00: return "nop";
        case 0x01: return "aconst_null";
        case 0x02: return "iconst_m1";
        case 0x03: return "iconst_0";
        case 0x04: return "iconst_1";
        case 0x05: return "iconst_2";
        case 0x06: return "iconst_3";
        case 0x07: return "iconst_4";
        case 0x08: return "iconst_5";
        case 0x09: return "lconst_0";
        case 0x0a: return "lconst_1";
        case 0x0b: return "fconst_0";
        case 0x0c: return "fconst_1";
        case 0x0d: return "fconst_2";
        case 0x10: return "bipush";
        case 0x11: return "sipush";
        case 0x12: return "ldc";
        case 0x13: return "ldc_w";
        case 0x14: return "ldc2_w";
        case 0x15: return "iload";
        case 0x16: return "lload";
        case 0x17: return "fload";
        case 0x19: return "aload";
        case 0x1a: return "iload_0";
        case 0x1b: return "iload_1";
        case 0x1c: return "iload_2";
        case 0x1d: return "iload_3";
        case 0x1e: return "lload_0";
        case 0x1f: return "lload_1";
        case 0x20: return "lload_2";
        case 0x21: return "lload_3";
        case 0x22: return "fload_0";
        case 0x23: return "fload_1";
        case 0x24: return "fload_2";
        case 0x25: return "fload_3";
        case 0x2a: return "aload_0";
        case 0x2b: return "aload_1";
        case 0x2c: return "aload_2";
        case 0x2d: return "aload_3";
        case 0x2e: return "iaload";
        case 0x2f: return "laload";
        case 0x30: return "faload";
        case 0x31: return "daload";
        case 0x32: return "aaload";
        case 0x36: return "istore";
        case 0x37: return "lstore";
        case 0x38: return "fstore";
        case 0x3a: return "astore";
        case 0x3b: return "istore_0";
        case 0x3c: return "istore_1";
        case 0x3d: return "istore_2";
        case 0x3e: return "istore_3";
        case 0x3f: return "lstore_0";
        case 0x40: return "lstore_1";
        case 0x41: return "lstore_2";
        case 0x42: return "lstore_3";
        case 0x43: return "fstore_0";
        case 0x44: return "fstore_1";
        case 0x45: return "fstore_2";
        case 0x46: return "fstore_3";
        case 0x4b: return "astore_0";
        case 0x4c: return "astore_1";
        case 0x4d: return "astore_2";
        case 0x4e: return "astore_3";
        case 0x4f: return "iastore";
        case 0x50: return "lastore";
        case 0x51: return "fastore";
        case 0x52: return "dastore";
        case 0x53: return "aastore";
        case 0x33: return "baload";
        case 0x34: return "caload";
        case 0x35: return "saload";
        case 0x54: return "bastore";
        case 0x55: return "castore";
        case 0x56: return "sastore";
        case 0x60: return "iadd";
        case 0x61: return "ladd";
        case 0x62: return "fadd";
        case 0x64: return "isub";
        case 0x65: return "lsub";
        case 0x66: return "fsub";
        case 0x68: return "imul";
        case 0x69: return "lmul";
        case 0x6a: return "fmul";
        case 0x6c: return "idiv";
        case 0x6d: return "ldiv";
        case 0x6e: return "fdiv";
        case 0x70: return "irem";
        case 0x71: return "lrem";
        case 0x72: return "frem";
        case 0x74: return "ineg";
        case 0x75: return "lneg";
        case 0x76: return "fneg";
        case 0x78: return "ishl";
        case 0x79: return "lshl";
        case 0x7a: return "ishr";
        case 0x7b: return "lshr";
        case 0x7c: return "iushr";
        case 0x7d: return "lushr";
        case 0x7e: return "iand";
        case 0x7f: return "land";
        case 0x80: return "ior";
        case 0x81: return "lor";
        case 0x82: return "ixor";
        case 0x83: return "lxor";
        case 0x84: return "iinc";
        case 0x85: return "i2l";
        case 0x86: return "i2f";
        case 0x88: return "l2i";
        case 0x89: return "l2f";
        case 0x8b: return "f2i";
        case 0x8c: return "f2l";
        case 0x94: return "lcmp";
        case 0x95: return "fcmpl";
        case 0x96: return "fcmpg";
        case 0x99: return "ifeq";
        case 0x9a: return "ifne";
        case 0x9b: return "iflt";
        case 0x9c: return "ifge";
        case 0x9d: return "ifgt";
        case 0x9e: return "ifle";
        case 0x9f: return "if_icmpeq";
        case 0xa0: return "if_icmpne";
        case 0xa1: return "if_icmplt";
        case 0xa2: return "if_icmpge";
        case 0xa3: return "if_icmpgt";
        case 0xa4: return "if_icmple";
        case 0xa5: return "if_acmpeq";
        case 0xa6: return "if_acmpne";
        case 0xaa: return "tableswitch";
        case 0xab: return "lookupswitch";
        case 0xa7: return "goto";
        case 0xb8: return "invokestatic";
        case 0xbc: return "newarray";
        case 0xbd: return "anewarray";
        case 0xc5: return "multianewarray";
        case 0xbe: return "arraylength";
        case 0xc0: return "checkcast";
        case 0xc1: return "instanceof";
        case 0xc2: return "monitorenter";
        case 0xc3: return "monitorexit";
        case 0xc6: return "ifnull";
        case 0xc7: return "ifnonnull";
        case 0xac: return "ireturn";
        case 0xad: return "lreturn";
        case 0xae: return "freturn";
        case 0xb0: return "areturn";
        case 0xb1: return "return";
        case 0x57: return "pop";
        case 0x58: return "pop2";
        case 0x59: return "dup";
        case 0x5a: return "dup_x1";
        case 0x5b: return "dup_x2";
        case 0x5c: return "dup2";
        case 0x5d: return "dup2_x1";
        case 0x5e: return "dup2_x2";
        case 0x5f: return "swap";
        case 0xb2: return "getstatic";
        case 0xb3: return "putstatic";
        case 0xb4: return "getfield";
        case 0xb5: return "putfield";
        case 0xbb: return "new";
        case 0xb6: return "invokevirtual";
        case 0xb7: return "invokespecial";
        case 0xb9: return "invokeinterface";
        case 0xba: return "invokedynamic";
        default: return NULL;
    }
}

static int operand_len(uint8_t op) {
    switch (op) {
        case 0x10: case 0x12: case 0x15: case 0x16: case 0x17: case 0x19:
        case 0x36: case 0x37: case 0x38: case 0x3a: case 0xbc: return 1;
        case 0x11: case 0x13: case 0x14: case 0x84:
        case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e:
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4:
        case 0xa5: case 0xa6:
        case 0xa7: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6:
        case 0xb7: case 0xb8: case 0xbb: case 0xbd:
        case 0xc0: case 0xc1: case 0xc6: case 0xc7: return 2;
        case 0xb9: return 4;   /* index + count + 0 */
        case 0xba: return 4;   /* index + 2 个零字节 */
        case 0xc5: return 3;   /* index + dimensions */
        default: return 0;
    }
}

static int insn_advance(const MethodInfo *m, uint32_t pc) {
    if (!m || !m->code || pc >= m->code_len) return 0;
    uint8_t op = m->code[pc];
    if (op == 0xaa || op == 0xab) {
        uint32_t pad = (4 - ((pc + 1) % 4)) % 4;
        if (pc + 1 + pad + 8 > m->code_len) return 1;
        const uint8_t *base = m->code + pc + 1 + pad;
        if (op == 0xaa) {
            if (pc + 1 + pad + 12 > m->code_len) return 1;
            int32_t low = (int32_t)rd_u4(base + 4);
            int32_t high = (int32_t)rd_u4(base + 8);
            int64_t n = (int64_t)high - (int64_t)low + 1;
            if (n < 0 || n > 0x100000) return 1;
            return 1 + (int)pad + 12 + (int)(n * 4);
        }
        int32_t npairs = (int32_t)rd_u4(base + 4);
        if (npairs < 0) return 1;
        return 1 + (int)pad + 8 + (int)npairs * 8;
    }
    return 1 + operand_len(op);
}

static int is_branch(uint8_t op) {
    return op == 0x99 || op == 0x9a ||
           (op >= 0x9f && op <= 0xa6) || op == 0xa7 ||
           op == 0xc6 || op == 0xc7;
}

static void print_code(const ClassFile *cf, const MethodInfo *m) {
    printf("    Code: max_stack=%u max_locals=%u\n", m->max_stack, m->max_locals);
    uint32_t i = 0;
    while (i < m->code_len) {
        uint8_t op = m->code[i];
        int n = operand_len(op);
        if (i + 1u + (unsigned)n > m->code_len) n = 0;
        printf("      %04u: %02x", i, op);
        const char *name = opcode_name(op);
        if (name) printf(" %s", name);
        for (int j = 1; j <= n; j++) printf(" %02x", m->code[i + j]);
        if (n == 2 && is_branch(op)) {
            int16_t offset = (int16_t)rd_u2(m->code + i + 1);
            printf(" -> %d", (int)((int32_t)i + offset));
        }
        if (op == 0x12 && n == 1 && cf) {
            uint16_t idx = m->code[i + 1];
            if (idx < cf->cp_count && cf->cp[idx].tag == 8) {
                const char *s = cf_utf8(cf, cf->cp[idx].u.class_ref.name_index);
                printf(" ; String \"%s\"", s ? s : "?");
            } else if (idx < cf->cp_count && cf->cp[idx].tag == 3) {
                printf(" ; Integer %d",
                       (int32_t)(((uint32_t)cf->cp[idx].u.integer.hi << 16) |
                                 cf->cp[idx].u.integer.lo));
            }
        }
        if (op == 0xbc && n == 1) {
            uint8_t atype = m->code[i + 1];
            if (atype == 10) printf(" ; atype int");
            else if (atype == 8) printf(" ; atype byte");
            else if (atype == 5) printf(" ; atype char");
            else if (atype == 9) printf(" ; atype short");
            else printf(" ; atype %u", atype);
        }
        if (op == 0xbd && n == 2 && cf) {
            uint16_t idx = rd_u2(m->code + i + 1);
            const char *name2 = NULL;
            if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 7) {
                name2 = cf_utf8(cf, cf->cp[idx].u.class_ref.name_index);
            }
            printf(" ; class %s", name2 ? name2 : "?");
        }
        if (op == 0xb9 && n == 4 && cf) {
            uint16_t idx = rd_u2(m->code + i + 1);
            const char *name2 = NULL;
            const char *desc2 = NULL;
            if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 11) {
                uint16_t ni = cf->cp[idx].u.ref.name_and_type_index;
                if (ni > 0 && ni < cf->cp_count && cf->cp[ni].tag == 12) {
                    name2 = cf_utf8(cf, cf->cp[ni].u.nat.name_index);
                    desc2 = cf_utf8(cf, cf->cp[ni].u.nat.desc_index);
                }
            }
            printf(" ; #%u:%s:%s, count=%u", idx, name2 ? name2 : "?",
                   desc2 ? desc2 : "?", m->code[i + 3]);
        }
        if (op == 0xba && n == 4 && cf) {
            uint16_t idx = rd_u2(m->code + i + 1);
            const char *name2 = NULL;
            const char *desc2 = NULL;
            if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 18) {
                uint16_t ni = cf->cp[idx].u.ref.name_and_type_index;
                if (ni > 0 && ni < cf->cp_count && cf->cp[ni].tag == 12) {
                    name2 = cf_utf8(cf, cf->cp[ni].u.nat.name_index);
                    desc2 = cf_utf8(cf, cf->cp[ni].u.nat.desc_index);
                }
            }
            printf(" ; #%u:%s:%s", idx, name2 ? name2 : "?",
                   desc2 ? desc2 : "?");
        }
        putchar('\n');
        if (op == 0xaa || op == 0xab) {
            int adv = insn_advance(m, i);
            printf(" ; len %d", adv > 0 ? adv : 1);
        }
        int adv = insn_advance(m, i);
        if (adv <= 0) adv = 1;
        i += (uint32_t)adv;
    }
}

static void print_cp(const ClassFile *cf) {
    printf("  Constant pool:\n");
    for (uint16_t i = 1; i < cf->cp_count; i++) {
        CpEntry *e = &cf->cp[i];
        switch (e->tag) {
            case 1:
                printf("    #%-2u Utf8 %s\n", i, e->u.utf8.bytes);
                break;
            case 3:
                printf("    #%-2u Integer %d\n", i,
                       (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
                break;
            case 8:
                printf("    #%-2u String \"%s\"\n", i,
                       cf_utf8(cf, e->u.class_ref.name_index));
                break;
            case 7: case 16: case 19: case 20:
                if (e->tag == 16) {
                    printf("    #%-2u MethodType %s\n", i,
                           cf_utf8(cf, e->u.class_ref.name_index));
                } else {
                    printf("    #%-2u tag=%u name=#%u\n", i, e->tag,
                           e->u.class_ref.name_index);
                }
                break;
            case 9: case 10: case 11: case 12: case 17: case 18:
                printf("    #%-2u tag=%u #%u,#%u\n", i, e->tag,
                       e->u.ref.class_index, e->u.ref.name_and_type_index);
                break;
            case 15:
                printf("    #%-2u MethodHandle kind=%u ref=#%u\n", i,
                       e->u.handle.ref_kind, e->u.handle.ref_index);
                break;
            case 0:
                break;
            default:
                printf("    #%-2u tag=%u\n", i, e->tag);
                break;
        }
    }
}

static const char *class_name(const ClassFile *cf, uint16_t index) {
    if (index == 0 || index >= cf->cp_count || cf->cp[index].tag != 7) return "<unknown>";
    const char *name = cf_utf8(cf, cf->cp[index].u.class_ref.name_index);
    return name ? name : "<unknown>";
}

static void print_bootstraps(const ClassFile *cf) {
    if (!cf->bootstrap_count) return;
    printf("  BootstrapMethods:\n");
    for (uint16_t i = 0; i < cf->bootstrap_count; i++) {
        const BootstrapMethod *b = &cf->bootstraps[i];
        uint8_t kind = 0;
        uint16_t ref = 0;
        const char *owner = NULL;
        const char *name = NULL;
        const char *desc = NULL;
        if (cf->method_handle(cf, b->method_ref, &kind, &ref) == 0) {
            if (ref > 0 && ref < cf->cp_count && cf->cp[ref].tag == 10) {
                uint16_t ni = cf->cp[ref].u.ref.name_and_type_index;
                if (ni > 0 && ni < cf->cp_count && cf->cp[ni].tag == 12) {
                    name = cf_utf8(cf, cf->cp[ni].u.nat.name_index);
                    desc = cf_utf8(cf, cf->cp[ni].u.nat.desc_index);
                }
                owner = cf->ref_class_name(cf, ref);
            }
        }
        printf("    %u: kind=%u %s.%s:%s\n", i, kind, owner ? owner : "?",
               name ? name : "?", desc ? desc : "?");
        for (uint16_t a = 0; a < b->arg_count; a++) {
            uint16_t idx = b->args[a];
            if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 8) {
                printf("      arg %u: String \"%s\"\n", a,
                       cf_utf8(cf, cf->cp[idx].u.class_ref.name_index));
            } else if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 3) {
                printf("      arg %u: Integer %d\n", a,
                       (int32_t)(((uint32_t)cf->cp[idx].u.integer.hi << 16) |
                                 cf->cp[idx].u.integer.lo));
            } else if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 16) {
                printf("      arg %u: MethodType %s\n", a,
                       cf_utf8(cf, cf->cp[idx].u.class_ref.name_index));
            } else if (idx > 0 && idx < cf->cp_count && cf->cp[idx].tag == 15) {
                uint8_t k = 0;
                uint16_t r = 0;
                if (cf->method_handle(cf, idx, &k, &r) == 0) {
                    printf("      arg %u: MethodHandle kind=%u ref=#%u\n", a, k, r);
                } else {
                    printf("      arg %u: #%u\n", a, idx);
                }
            } else {
                printf("      arg %u: #%u\n", a, idx);
            }
        }
    }
}

int csgp_dump(const char *class_path, int show_code, int show_verbose) {
    size_t len = 0;
    uint8_t *data = read_file(class_path, &len);
    if (!data) return -1;

    ClassFile cf;
    class_file_init(&cf);
    if (cf.read(&cf, data, len) != 0) {
        fprintf(stderr, "csgp: invalid class file: %s\n", class_path);
        free(data);
        return -1;
    }

    printf("Classfile %s\n", class_path);
    printf("  minor version: %u\n", cf.minor);
    printf("  major version: %u\n", cf.major);
    printf("  flags: %s\n", flags_string(cf.access_flags, 1));
    printf("  this class: %s\n", class_name(&cf, cf.this_class));
    printf("  super class: %s\n", class_name(&cf, cf.super_class));

    if (show_verbose) {
        print_cp(&cf);
        print_bootstraps(&cf);
    }

    printf("{\n");
    for (uint16_t i = 0; i < cf.methods_count; i++) {
        MethodInfo *m = &cf.methods[i];
        const char *desc = cf_utf8(&cf, m->desc_index);
        const char *mname = cf_utf8(&cf, m->name_index);
        int is_ctor = mname && strcmp(mname, "<init>") == 0;
        if (is_ctor) mname = class_name(&cf, cf.this_class);
        printf("  %s ", flags_string(m->access_flags, 0));
        if (!is_ctor) {
            print_return_type(desc);
            printf(" ");
        }
        printf("%s", mname ? mname : "<unknown>");
        print_params(desc);
        printf(";\n");
        if (show_code && m->code) print_code(&cf, m);
    }
    printf("}\n");

    cf.free(&cf);
    free(data);
    return 0;
}
