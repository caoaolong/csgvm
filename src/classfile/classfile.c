#include "classfile.h"
#include "codegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CP_MAX 256

const char *cf_utf8(const ClassFile *cf, uint16_t index) {
    if (!cf || !cf->cp || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 1) return NULL;
    return (const char *)e->u.utf8.bytes;
}

typedef struct {
    uint8_t tag;
    uint16_t a;
    uint16_t b;
    char *text;
} CpItem;

static uint16_t cp_add(CpItem *cp, int *n, uint8_t tag, uint16_t a, uint16_t b, const char *text) {
    for (int i = 1; i < *n; i++) {
        CpItem *e = &cp[i];
        if (e->tag != tag || e->a != a || e->b != b) continue;
        if (text && e->text && strcmp(text, e->text) == 0) return (uint16_t)i;
        if (!text && !e->text) return (uint16_t)i;
    }
    if (*n >= CP_MAX) return 0;
    CpItem *e = &cp[*n];
    e->tag = tag;
    e->a = a;
    e->b = b;
    e->text = NULL;
    if (text) {
        size_t len = strlen(text) + 1;
        e->text = malloc(len);
        if (!e->text) return 0;
        memcpy(e->text, text, len);
    }
    return (uint16_t)(*n)++;
}

static uint16_t cp_utf8(CpItem *cp, int *n, const char *s) {
    return cp_add(cp, n, 1, 0, 0, s);
}

static uint16_t cp_class(CpItem *cp, int *n, const char *name) {
    uint16_t ni = cp_utf8(cp, n, name);
    return cp_add(cp, n, 7, ni, 0, NULL);
}

static uint16_t cp_nat(CpItem *cp, int *n, const char *name, const char *desc) {
    uint16_t ni = cp_utf8(cp, n, name);
    uint16_t di = cp_utf8(cp, n, desc);
    return cp_add(cp, n, 12, ni, di, NULL);
}

static uint16_t cp_fieldref(CpItem *cp, int *n, const char *cls, const char *name, const char *desc) {
    uint16_t ci = cp_class(cp, n, cls);
    uint16_t ni = cp_nat(cp, n, name, desc);
    return cp_add(cp, n, 9, ci, ni, NULL);
}

static uint16_t cp_methodref(CpItem *cp, int *n, const char *cls, const char *name, const char *desc) {
    uint16_t ci = cp_class(cp, n, cls);
    uint16_t ni = cp_nat(cp, n, name, desc);
    return cp_add(cp, n, 10, ci, ni, NULL);
}

static uint16_t cp_string(CpItem *cp, int *n, const char *text) {
    uint16_t si = cp_utf8(cp, n, text);
    return cp_add(cp, n, 8, si, 0, NULL);
}

static const char *type_descriptor(IrType type) {
    switch (type) {
        case TY_INT: return "I";
        case TY_BOOL: return "Z";
        case TY_STRING: return "Ljava/lang/String;";
        case TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case TY_INT_ARRAY: return "[I";
        default: return "V";
    }
}

static char *build_descriptor(const IrMethod *m) {
    size_t need = 3; /* '(' ')' '\0' */
    for (int i = 0; i < m->param_count; i++) {
        need += strlen(type_descriptor(m->params[i].type));
    }
    need += strlen(type_descriptor(m->return_type));

    char *buf = malloc(need);
    if (!buf) return NULL;
    size_t at = 0;
    buf[at++] = '(';
    for (int i = 0; i < m->param_count; i++) {
        const char *d = type_descriptor(m->params[i].type);
        size_t len = strlen(d);
        memcpy(buf + at, d, len);
        at += len;
    }
    buf[at++] = ')';
    const char *ret = type_descriptor(m->return_type);
    size_t rlen = strlen(ret);
    memcpy(buf + at, ret, rlen);
    at += rlen;
    buf[at] = 0;
    return buf;
}

static void emit_method(Buffer *b, uint16_t access, uint16_t name, uint16_t desc,
                        uint16_t code_attr, uint16_t max_stack, uint16_t max_locals,
                        const uint8_t *code, uint16_t code_len) {
    buf_u2(b, access);
    buf_u2(b, name);
    buf_u2(b, desc);
    buf_u2(b, 1);
    buf_u2(b, code_attr);
    buf_u4(b, 12u + code_len);
    buf_u2(b, max_stack);
    buf_u2(b, max_locals);
    buf_u4(b, code_len);
    buf_bytes(b, code, code_len);
    buf_u2(b, 0);
    buf_u2(b, 0);
}

static void emit_int_push(CpItem *cp, int *n, Buffer *code, int32_t v) {
    if (v >= -1 && v <= 5) {
        buf_u1(code, v == -1 ? 0x02 : (uint8_t)(0x03 + v));
    } else if (v >= -128 && v <= 127) {
        buf_u1(code, 0x10);
        buf_u1(code, (uint8_t)(int8_t)v);
    } else if (v >= -32768 && v <= 32767) {
        buf_u1(code, 0x11);
        buf_u2(code, (uint16_t)(int16_t)v);
    } else {
        uint16_t idx = cp_add(cp, n, 3, (uint16_t)(v >> 16), (uint16_t)v, NULL);
        buf_u1(code, 0x12);
        buf_u1(code, (uint8_t)idx);
    }
}

typedef struct {
    CpItem *cp;
    int *n;
    const char *class_name;
    uint16_t field_ref;
    uint16_t println_int_ref;
    uint16_t println_string_ref;
    uint16_t println_bool_ref;
} CgCtx;

static void push_int_cb(void *ctx, int32_t value, Buffer *code) {
    CgCtx *c = ctx;
    emit_int_push(c->cp, c->n, code, value);
}

static void push_string_cb(void *ctx, const char *text, Buffer *code) {
    CgCtx *c = ctx;
    uint16_t idx = cp_string(c->cp, c->n, text);
    if (!idx || idx > 255) {
        fprintf(stderr, "csgc: string constant pool index out of range\n");
        return;
    }
    buf_u1(code, 0x12);
    buf_u1(code, (uint8_t)idx);
}

static void ensure_print_refs(CgCtx *c) {
    if (!c->field_ref) {
        c->field_ref = cp_fieldref(c->cp, c->n, "java/lang/System", "out", "Ljava/io/PrintStream;");
        c->println_int_ref = cp_methodref(c->cp, c->n, "java/io/PrintStream", "println", "(I)V");
        c->println_string_ref = cp_methodref(c->cp, c->n, "java/io/PrintStream", "println",
                                             "(Ljava/lang/String;)V");
        c->println_bool_ref = cp_methodref(c->cp, c->n, "java/io/PrintStream", "println", "(Z)V");
    }
}

static void getstatic_out_cb(void *ctx, Buffer *code) {
    CgCtx *c = ctx;
    ensure_print_refs(c);
    buf_u1(code, 0xb2);
    buf_u2(code, c->field_ref);
}

static void invoke_println_cb(void *ctx, Buffer *code, IrType type) {
    CgCtx *c = ctx;
    ensure_print_refs(c);
    uint16_t ref = c->println_int_ref;
    if (type == TY_STRING) ref = c->println_string_ref;
    else if (type == TY_BOOL) ref = c->println_bool_ref;
    buf_u1(code, 0xb6);
    buf_u2(code, ref);
}

static void invoke_static_cb(void *ctx, Buffer *code, const IrMethod *method) {
    CgCtx *c = ctx;
    char *desc = build_descriptor(method);
    if (!desc) return;
    uint16_t ref = cp_methodref(c->cp, c->n, c->class_name, method->name, desc);
    free(desc);
    buf_u1(code, 0xb8);
    buf_u2(code, ref);
}

static void new_array_cb(void *ctx, Buffer *code, IrType elem_type) {
    CgCtx *c = ctx;
    if (elem_type == TY_INT) {
        buf_u1(code, 0xbc);            /* newarray */
        buf_u1(code, 10);              /* atype = T_INT */
    } else {
        uint16_t cls = cp_class(c->cp, c->n, "java/lang/String");
        buf_u1(code, 0xbd);            /* anewarray */
        buf_u2(code, cls);
    }
}

int cf_write_program(const IrProgram *p, Buffer *out) {
    CpItem cp[CP_MAX];
    int n = 1;
    memset(cp, 0, sizeof(cp));

    uint16_t this_class = cp_class(cp, &n, p->class_name);
    uint16_t super_class = cp_class(cp, &n, "java/lang/Object");
    uint16_t code_attr = cp_utf8(cp, &n, "Code");
    uint16_t init_name = cp_utf8(cp, &n, "<init>");
    uint16_t void_desc = cp_utf8(cp, &n, "()V");
    uint16_t init_ref = cp_methodref(cp, &n, "java/lang/Object", "<init>", "()V");

    int count = p->method_count;
    uint16_t *mname = calloc((size_t)count + 1, sizeof(*mname));
    uint16_t *mdesc = calloc((size_t)count + 1, sizeof(*mdesc));
    uint16_t *mstack = calloc((size_t)count + 1, sizeof(*mstack));
    uint16_t *mlocals = calloc((size_t)count + 1, sizeof(*mlocals));
    Buffer *codes = calloc((size_t)count + 1, sizeof(*codes));
    if (!mname || !mdesc || !mstack || !mlocals || !codes) {
        free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
        for (int i = 1; i < n; i++) free(cp[i].text);
        return -1;
    }
    for (int i = 0; i < count; i++) buf_init(&codes[i]);

    CgCtx cctx;
    cctx.cp = cp;
    cctx.n = &n;
    cctx.class_name = p->class_name;
    cctx.field_ref = 0;
    cctx.println_int_ref = 0;
    cctx.println_string_ref = 0;
    cctx.println_bool_ref = 0;

    cg_reset_error();
    cg_set_source(p->src_name);

    CgEnv env;
    env.opaque = &cctx;
    env.program = p;
    env.push_int = push_int_cb;
    env.push_string = push_string_cb;
    env.getstatic_out = getstatic_out_cb;
    env.invoke_println = invoke_println_cb;
    env.invoke_static = invoke_static_cb;
    env.new_array = new_array_cb;

    for (int i = 0; i < p->method_count; i++) {
        const IrMethod *m = &p->methods[i];
        char *desc = build_descriptor(m);
        if (!desc) {
            cg_error_at(m->line, m->col, "out of memory");
            break;
        }
        mname[i] = cp_utf8(cp, &n, m->name);
        mdesc[i] = cp_utf8(cp, &n, desc);
        free(desc);

        cg_emit_stmts(m, &codes[i], &env);
        int stack = cg_stmts_stack(m->stmts, m->stmt_count);
        if (m->return_type != TY_VOID &&
            !cg_stmts_always_return(m->stmts, m->stmt_count)) {
            cg_error_at(m->line, m->col, "missing return statement");
            /* 报错后仍补一个 return，避免生成的字节码越界（文件不会写出） */
            emit_int_push(cp, &n, &codes[i], 0);
            buf_u1(&codes[i], 0xac);
            if (stack < 1) stack = 1;
        }
        if (m->return_type == TY_VOID) buf_u1(&codes[i], 0xb1);
        mstack[i] = (uint16_t)stack;
        mlocals[i] = (uint16_t)(m->locals.base +
                                (m->locals.max_count > m->locals.count
                                     ? m->locals.max_count
                                     : m->locals.count));
    }

    if (cg_had_error()) {
        for (int i = 0; i < count; i++) buf_free(&codes[i]);
        for (int i = 1; i < n; i++) free(cp[i].text);
        free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
        return -1;
    }

    buf_u4(out, 0xCAFEBABEu);
    buf_u2(out, 0);
    /* 临时降级到 Java 5：带分支的方法在 major>=50 时需要 StackMapTable，
       等实现该属性后再恢复为 52。Java 17 仍能加载并执行 major 49。 */
    buf_u2(out, 49);
    buf_u2(out, (uint16_t)n);
    for (int i = 1; i < n; i++) {
        CpItem *e = &cp[i];
        buf_u1(out, e->tag);
        switch (e->tag) {
            case 1:
                buf_utf8(out, e->text);
                break;
            case 3: case 4:
                buf_u2(out, e->a);
                buf_u2(out, e->b);
                break;
            case 5: case 6:
                buf_u2(out, e->a);
                buf_u2(out, e->b);
                buf_u2(out, 0);
                buf_u2(out, 0);
                i++;
                break;
            case 7: case 8: case 16: case 19: case 20:
                buf_u2(out, e->a);
                break;
            default:
                buf_u2(out, e->a);
                buf_u2(out, e->b);
                break;
        }
    }

    buf_u2(out, ACC_PUBLIC | ACC_SUPER);
    buf_u2(out, this_class);
    buf_u2(out, super_class);
    buf_u2(out, 0);
    buf_u2(out, 0);
    buf_u2(out, (uint16_t)(1 + p->method_count));

    uint8_t init_code[5] = {0x2a, 0xb7, (uint8_t)(init_ref >> 8), (uint8_t)init_ref, 0xb1};
    emit_method(out, ACC_PUBLIC, init_name, void_desc, code_attr, 1, 1,
                init_code, (uint16_t)sizeof(init_code));

    for (int i = 0; i < p->method_count; i++) {
        emit_method(out, ACC_PUBLIC | ACC_STATIC, mname[i], mdesc[i], code_attr,
                    mstack[i], mlocals[i], codes[i].data, (uint16_t)codes[i].len);
    }

    buf_u2(out, 0);

    for (int i = 0; i < count; i++) buf_free(&codes[i]);
    free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
    for (int i = 1; i < n; i++) free(cp[i].text);
    (void)code_attr;
    return 0;
}

static int skip_members(const uint8_t *d, size_t len, size_t *pos, uint16_t count) {
    size_t p = *pos;
    for (uint16_t i = 0; i < count; i++) {
        if (p + 8 > len) return -1;
        uint16_t attrs = rd_u2(d + p + 6);
        p += 8;
        for (uint16_t a = 0; a < attrs; a++) {
            if (p + 6 > len) return -1;
            uint32_t alen = rd_u4(d + p + 2);
            p += 6;
            if (alen > len - p) return -1;
            p += alen;
        }
    }
    *pos = p;
    return 0;
}

static int parse_methods(const uint8_t *d, size_t len, size_t *pos, ClassFile *cf) {
    size_t p = *pos;
    if (p + 2 > len) return -1;
    cf->methods_count = rd_u2(d + p);
    p += 2;
    cf->methods = calloc(cf->methods_count ? cf->methods_count : 1, sizeof(MethodInfo));
    if (!cf->methods) return -1;

    for (uint16_t i = 0; i < cf->methods_count; i++) {
        if (p + 8 > len) return -1;
        MethodInfo *m = &cf->methods[i];
        m->access_flags = rd_u2(d + p);
        m->name_index = rd_u2(d + p + 2);
        m->desc_index = rd_u2(d + p + 4);
        uint16_t attrs = rd_u2(d + p + 6);
        p += 8;

        for (uint16_t a = 0; a < attrs; a++) {
            if (p + 6 > len) return -1;
            uint16_t aname = rd_u2(d + p);
            uint32_t alen = rd_u4(d + p + 2);
            p += 6;
            if (alen > len - p) return -1;

            const char *name = cf_utf8(cf, aname);
            if (name && strcmp(name, "Code") == 0) {
                if (alen < 12) return -1;
                const uint8_t *attr = d + p;
                m->max_stack = rd_u2(attr);
                m->max_locals = rd_u2(attr + 2);
                uint32_t clen = rd_u4(attr + 4);
                if (clen > alen - 12) return -1;
                m->code = malloc(clen ? clen : 1);
                if (!m->code) return -1;
                memcpy(m->code, attr + 8, clen);
                m->code_len = clen;
            }
            p += alen;
        }
    }
    *pos = p;
    return 0;
}

int cf_read(const uint8_t *d, size_t len, ClassFile *cf) {
    memset(cf, 0, sizeof(*cf));
    size_t p = 0;
    if (len < 10 || rd_u4(d) != 0xCAFEBABEu) return -1;
    cf->minor = rd_u2(d + 4);
    cf->major = rd_u2(d + 6);
    p = 8;

    if (p + 2 > len) return -1;
    cf->cp_count = rd_u2(d + p);
    p += 2;
    cf->cp = calloc(cf->cp_count ? cf->cp_count : 1, sizeof(CpEntry));
    if (!cf->cp) return -1;

    for (uint16_t i = 1; i < cf->cp_count; i++) {
        if (p >= len) return -1;
        uint8_t tag = d[p++];
        cf->cp[i].tag = tag;
        switch (tag) {
            case 1: {
                if (p + 2 > len) return -1;
                uint16_t n = rd_u2(d + p);
                p += 2;
                if (n > len - p) return -1;
                cf->cp[i].u.utf8.bytes = malloc((size_t)n + 1);
                if (!cf->cp[i].u.utf8.bytes) return -1;
                memcpy(cf->cp[i].u.utf8.bytes, d + p, n);
                cf->cp[i].u.utf8.bytes[n] = 0;
                cf->cp[i].u.utf8.len = n;
                p += n;
                break;
            }
            case 7: case 8: case 16: case 19: case 20:
                if (p + 2 > len) return -1;
                cf->cp[i].u.class_ref.name_index = rd_u2(d + p);
                p += 2;
                break;
            case 3:
                if (p + 4 > len) return -1;
                cf->cp[i].u.integer.hi = rd_u2(d + p);
                cf->cp[i].u.integer.lo = rd_u2(d + p + 2);
                p += 4;
                break;
            case 4:
                if (p + 4 > len) return -1;
                p += 4;
                break;
            case 5: case 6:
                if (p + 8 > len) return -1;
                p += 8;
                i++;
                break;
            case 9: case 10: case 11: case 12: case 17: case 18:
                if (p + 4 > len) return -1;
                cf->cp[i].u.ref.class_index = rd_u2(d + p);
                cf->cp[i].u.ref.name_and_type_index = rd_u2(d + p + 2);
                p += 4;
                break;
            case 15:
                if (p + 3 > len) return -1;
                p += 3;
                break;
            default:
                return -1;
        }
    }

    if (p + 8 > len) return -1;
    cf->access_flags = rd_u2(d + p);
    cf->this_class = rd_u2(d + p + 2);
    cf->super_class = rd_u2(d + p + 4);
    uint16_t interfaces = rd_u2(d + p + 6);
    p += 8;
    if ((size_t)interfaces * 2 > len - p) return -1;
    p += (size_t)interfaces * 2;

    if (p + 2 > len) return -1;
    uint16_t fields = rd_u2(d + p);
    p += 2;
    if (skip_members(d, len, &p, fields) != 0) return -1;
    if (parse_methods(d, len, &p, cf) != 0) return -1;
    return 0;
}

const MethodInfo *cf_find_method(const ClassFile *cf, const char *name, const char *desc) {
    if (!cf) return NULL;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *m = &cf->methods[i];
        const char *mn = cf_utf8(cf, m->name_index);
        const char *md = cf_utf8(cf, m->desc_index);
        if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) return m;
    }
    return NULL;
}

const MethodInfo *cf_find_method_named(const ClassFile *cf, const char *name) {
    if (!cf) return NULL;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const char *mn = cf_utf8(cf, cf->methods[i].name_index);
        if (mn && strcmp(mn, name) == 0) return &cf->methods[i];
    }
    return NULL;
}

void cf_free(ClassFile *cf) {
    if (!cf) return;
    if (cf->cp) {
        for (uint16_t i = 0; i < cf->cp_count; i++) {
            if (cf->cp[i].tag == 1) free(cf->cp[i].u.utf8.bytes);
        }
        free(cf->cp);
    }
    if (cf->methods) {
        for (uint16_t i = 0; i < cf->methods_count; i++) free(cf->methods[i].code);
        free(cf->methods);
    }
    memset(cf, 0, sizeof(*cf));
}
