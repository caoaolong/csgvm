/* ClassFile -> JSON。
   第三方库：cJSON（third_party/cJSON，MIT 许可证）。 */
#include "class_json.h"
#include "csg.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>

static const char *safe(const char *s) { return s ? s : ""; }

static const char *cp_tag_name(uint8_t tag) {
    switch (tag) {
        case 1:  return "Utf8";
        case 3:  return "Integer";
        case 7:  return "Class";
        case 8:  return "String";
        case 9:  return "Fieldref";
        case 10: return "Methodref";
        case 11: return "InterfaceMethodref";
        case 12: return "NameAndType";
        default: return "Unknown";
    }
}

static const char *opcode_name(uint8_t op) {
    switch (op) {
        case 0x00: return "nop";
        case 0x02: return "iconst_m1";
        case 0x03: return "iconst_0";
        case 0x04: return "iconst_1";
        case 0x05: return "iconst_2";
        case 0x06: return "iconst_3";
        case 0x07: return "iconst_4";
        case 0x08: return "iconst_5";
        case 0x10: return "bipush";
        case 0x11: return "sipush";
        case 0x12: return "ldc";
        case 0x15: return "iload";
        case 0x19: return "aload";
        case 0x1a: return "iload_0";
        case 0x1b: return "iload_1";
        case 0x1c: return "iload_2";
        case 0x1d: return "iload_3";
        case 0x2a: return "aload_0";
        case 0x2b: return "aload_1";
        case 0x2c: return "aload_2";
        case 0x2d: return "aload_3";
        case 0x2e: return "iaload";
        case 0x32: return "aaload";
        case 0x33: return "baload";
        case 0x34: return "caload";
        case 0x35: return "saload";
        case 0x36: return "istore";
        case 0x3a: return "astore";
        case 0x3b: return "istore_0";
        case 0x3c: return "istore_1";
        case 0x3d: return "istore_2";
        case 0x3e: return "istore_3";
        case 0x4b: return "astore_0";
        case 0x4c: return "astore_1";
        case 0x4d: return "astore_2";
        case 0x4e: return "astore_3";
        case 0x4f: return "iastore";
        case 0x53: return "aastore";
        case 0x54: return "bastore";
        case 0x55: return "castore";
        case 0x56: return "sastore";
        case 0x60: return "iadd";
        case 0x64: return "isub";
        case 0x68: return "imul";
        case 0x6c: return "idiv";
        case 0x70: return "irem";
        case 0x74: return "ineg";
        case 0x78: return "ishl";
        case 0x7a: return "ishr";
        case 0x7c: return "iushr";
        case 0x7e: return "iand";
        case 0x80: return "ior";
        case 0x82: return "ixor";
        case 0x99: return "ifeq";
        case 0x9a: return "ifne";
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
        case 0xac: return "ireturn";
        case 0xb1: return "return";
        case 0x57: return "pop";
        case 0x59: return "dup";
        case 0xb2: return "getstatic";
        case 0xb3: return "putstatic";
        case 0xb4: return "getfield";
        case 0xb5: return "putfield";
        case 0xbb: return "new";
        case 0xb6: return "invokevirtual";
        case 0xb7: return "invokespecial";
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
        default:   return NULL;
    }
}

static int operand_len(uint8_t op) {
    switch (op) {
        case 0x10: case 0x12: case 0x15: case 0x19:
        case 0x36: case 0x3a: case 0xbc:
            return 1;
        case 0x11: case 0x99: case 0x9a:
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4:
        case 0xa5: case 0xa6:
        case 0xa7: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6:
        case 0xb7: case 0xb8: case 0xbb: case 0xbd:
        case 0xc0: case 0xc1: case 0xc6: case 0xc7:
            return 2;
        case 0xc5:
            return 3; /* index + dimensions */
        default:
            return 0;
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

static void push_item(cJSON *arr, cJSON *item) {
    if (!arr) {
        cJSON_Delete(item);
        return;
    }
    if (!item) item = cJSON_CreateNull();
    if (!cJSON_AddItemToArray(arr, item)) cJSON_Delete(item);
}

static cJSON *cp_entry_to_json(const ClassFile *cf, uint16_t i) {
    cJSON *o = cJSON_CreateObject();
    if (!o || !cf || i == 0 || i >= cf->cp_count) return o;
    const CpEntry *e = &cf->cp[i];
    cJSON_AddNumberToObject(o, "index", i);
    cJSON_AddNumberToObject(o, "tag", e->tag);
    cJSON_AddStringToObject(o, "kind", cp_tag_name(e->tag));
    switch (e->tag) {
        case 1:
            cJSON_AddStringToObject(o, "text",
                                    e->u.utf8.bytes ? (const char *)e->u.utf8.bytes : "");
            break;
        case 3:
            cJSON_AddNumberToObject(
                o, "value",
                (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
            break;
        case 7:
            cJSON_AddNumberToObject(o, "name_index", e->u.class_ref.name_index);
            cJSON_AddStringToObject(o, "name",
                                    safe(cf_utf8(cf, e->u.class_ref.name_index)));
            break;
        case 8:
            cJSON_AddNumberToObject(o, "string_index", e->u.class_ref.name_index);
            cJSON_AddStringToObject(o, "text",
                                    safe(cf_utf8(cf, e->u.class_ref.name_index)));
            break;
        case 9:
        case 10:
        case 11:
            cJSON_AddNumberToObject(o, "class_index", e->u.ref.class_index);
            cJSON_AddNumberToObject(o, "name_and_type_index",
                                    e->u.ref.name_and_type_index);
            break;
        case 12:
            /* cf_read 把 NameAndType 存在 ref 两字段：name / desc */
            cJSON_AddNumberToObject(o, "name_index", e->u.ref.class_index);
            cJSON_AddNumberToObject(o, "desc_index", e->u.ref.name_and_type_index);
            cJSON_AddStringToObject(o, "name",
                                    safe(cf_utf8(cf, e->u.ref.class_index)));
            cJSON_AddStringToObject(o, "desc",
                                    safe(cf_utf8(cf, e->u.ref.name_and_type_index)));
            break;
        default:
            break;
    }
    return o;
}

static cJSON *code_to_json(const MethodInfo *m) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr || !m || !m->code) return arr;
    uint32_t i = 0;
    while (i < m->code_len) {
        uint8_t op = m->code[i];
        int n = operand_len(op);
        if (i + 1u + (unsigned)n > m->code_len) n = 0;

        cJSON *ins = cJSON_CreateObject();
        if (!ins) break;
        cJSON_AddNumberToObject(ins, "pc", i);
        {
            char hex[8];
            snprintf(hex, sizeof(hex), "0x%02x", op);
            cJSON_AddStringToObject(ins, "op", hex);
        }
        {
            const char *mn = opcode_name(op);
            cJSON_AddStringToObject(ins, "mnemonic", mn ? mn : "unknown");
        }
        cJSON *ops = cJSON_CreateArray();
        for (int j = 1; j <= n; j++) {
            cJSON_AddItemToArray(ops, cJSON_CreateNumber(m->code[i + j]));
        }
        cJSON_AddItemToObject(ins, "operands", ops);
        push_item(arr, ins);
        int adv = insn_advance(m, i);
        if (adv <= 0) adv = 1;
        i += (uint32_t)adv;
    }
    return arr;
}

static cJSON *method_to_json(const ClassFile *cf, const MethodInfo *m) {
    cJSON *o = cJSON_CreateObject();
    if (!o || !m) return o;
    cJSON_AddNumberToObject(o, "access_flags", m->access_flags);
    cJSON_AddStringToObject(o, "name", safe(cf_utf8(cf, m->name_index)));
    cJSON_AddStringToObject(o, "desc", safe(cf_utf8(cf, m->desc_index)));
    cJSON_AddNumberToObject(o, "max_stack", m->max_stack);
    cJSON_AddNumberToObject(o, "max_locals", m->max_locals);
    cJSON_AddNumberToObject(o, "code_length", m->code_len);
    cJSON_AddItemToObject(o, "code", code_to_json(m));
    return o;
}

char *class_to_json(const ClassFile *cf) {
    if (!cf) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddNumberToObject(root, "minor_version", cf->minor);
    cJSON_AddNumberToObject(root, "major_version", cf->major);
    cJSON_AddNumberToObject(root, "access_flags", cf->access_flags);
    cJSON_AddStringToObject(root, "this_class", safe(cf->class_name(cf)));
    {
        const char *super_name = NULL;
        if (cf->super_class > 0 && cf->super_class < cf->cp_count &&
            cf->cp[cf->super_class].tag == 7) {
            super_name = cf_utf8(cf, cf->cp[cf->super_class].u.class_ref.name_index);
        }
        cJSON_AddStringToObject(root, "super_class", safe(super_name));
    }

    cJSON *fields = cJSON_CreateArray();
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        cJSON *fo = cJSON_CreateObject();
        cJSON_AddNumberToObject(fo, "access_flags", cf->fields[i].access_flags);
        cJSON_AddStringToObject(fo, "name", safe(cf_utf8(cf, cf->fields[i].name_index)));
        cJSON_AddStringToObject(fo, "desc", safe(cf_utf8(cf, cf->fields[i].desc_index)));
        push_item(fields, fo);
    }
    cJSON_AddItemToObject(root, "fields", fields);

    cJSON *cp = cJSON_CreateArray();
    for (uint16_t i = 1; i < cf->cp_count; i++) {
        if (cf->cp[i].tag == 0) continue;
        push_item(cp, cp_entry_to_json(cf, i));
    }
    cJSON_AddItemToObject(root, "constant_pool", cp);

    cJSON *methods = cJSON_CreateArray();
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        push_item(methods, method_to_json(cf, &cf->methods[i]));
    }
    cJSON_AddItemToObject(root, "methods", methods);

    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    return text;
}

void class_json_free(char *text) {
    if (text) cJSON_free(text);
}
