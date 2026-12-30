#include "classfile.h"
#include "prof.h"
#include "classpath.h"
#include "codegen.h"
#include "codegen.h"
#include "loader.h"
#include "stackmap.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CP_MAX 2048

static int g_emit_parameters = 0;

void cf_set_emit_parameters(int on) {
    g_emit_parameters = on ? 1 : 0;
}


typedef struct {
    uint8_t tag;
    uint16_t a;
    uint16_t b;
    char *text;
    int64_t i64; /* CONSTANT_Long / CONSTANT_Double 的 64 位载荷 */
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
    e->i64 = 0;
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

/* CONSTANT_InterfaceMethodref(11)：invokeinterface 的常量池项 */
static uint16_t cp_ifacemethodref(CpItem *cp, int *n, const char *cls,
                                  const char *name, const char *desc) {
    uint16_t ci = cp_class(cp, n, cls);
    uint16_t ni = cp_nat(cp, n, name, desc);
    return cp_add(cp, n, 11, ci, ni, NULL);
}

static uint16_t cp_string(CpItem *cp, int *n, const char *text) {
    uint16_t si = cp_utf8(cp, n, text);
    return cp_add(cp, n, 8, si, 0, NULL);
}

/* 按长度加入字符串常量：recipe 里允许出现 \u0001/\u0002 这类控制字符，
   只要求调用方保证没有 NUL（CONSTANT_Utf8 的写法限制） */
static uint16_t cp_string_n(CpItem *cp, int *n, const char *text, size_t len) {
    char *tmp = malloc(len + 1);
    if (!tmp) return 0;
    memcpy(tmp, text, len);
    tmp[len] = 0;
    uint16_t idx = cp_string(cp, n, tmp);
    free(tmp);
    return idx;
}

/* CONSTANT_MethodHandle：ref_kind 取 1..9（6 = REF_invokeStatic） */
static uint16_t cp_method_handle(CpItem *cp, int *n, uint8_t ref_kind, uint16_t ref) {
    return cp_add(cp, n, 15, ref_kind, ref, NULL);
}

/* CONSTANT_InvokeDynamic：a = BootstrapMethods 下标，b = NameAndType */
static uint16_t cp_invoke_dynamic(CpItem *cp, int *n, uint16_t bsm, uint16_t nat) {
    return cp_add(cp, n, 18, bsm, nat, NULL);
}

/* CONSTANT_MethodType(16)：唯一的 u2 是方法描述符的 Utf8 下标 */
static uint16_t cp_method_type(CpItem *cp, int *n, const char *desc) {
    uint16_t di = cp_utf8(cp, n, desc);
    return cp_add(cp, n, 16, di, 0, NULL);
}

static const char *type_descriptor(IrType type, const char *class_name) {
    switch (type) {
        case TY_INT: return "I";
        case TY_LONG: return "J";
        case TY_FLOAT: return "F";
        case TY_DOUBLE: return "D";
        case TY_BOOL: return "Z";
        case TY_STRING: return "Ljava/lang/String;";
        case TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case TY_INT_ARRAY: return "[I";
        case TY_BOOL_ARRAY: return "[Z";
        case TY_BOOL_ARRAY2: return "[[Z";
        case TY_BOOL_ARRAY3: return "[[[Z";
        case TY_BYTE_ARRAY: return "[B";
        case TY_CHAR_ARRAY: return "[C";
        case TY_SHORT_ARRAY: return "[S";
        case TY_LONG_ARRAY: return "[J";
        case TY_FLOAT_ARRAY: return "[F";
        case TY_DOUBLE_ARRAY: return "[D";
        case TY_INT_ARRAY2: return "[[I";
        case TY_BYTE_ARRAY2: return "[[B";
        case TY_CHAR_ARRAY2: return "[[C";
        case TY_SHORT_ARRAY2: return "[[S";
        case TY_STRING_ARRAY2: return "[[Ljava/lang/String;";
        case TY_LONG_ARRAY2: return "[[J";
        case TY_FLOAT_ARRAY2: return "[[F";
        case TY_DOUBLE_ARRAY2: return "[[D";
        case TY_INT_ARRAY3: return "[[[I";
        case TY_BYTE_ARRAY3: return "[[[B";
        case TY_CHAR_ARRAY3: return "[[[C";
        case TY_SHORT_ARRAY3: return "[[[S";
        case TY_STRING_ARRAY3: return "[[[Ljava/lang/String;";
        case TY_LONG_ARRAY3: return "[[[J";
        case TY_FLOAT_ARRAY3: return "[[[F";
        case TY_DOUBLE_ARRAY3: return "[[[D";
        case TY_REF_ARRAY: {
            static char buf[256];
            if (!class_name) return "[Ljava/lang/Object;";
            snprintf(buf, sizeof(buf), "[L%s;", class_name);
            return buf;
        }
        case TY_REF_ARRAY2: {
            static char buf[256];
            if (!class_name) return "[[Ljava/lang/Object;";
            snprintf(buf, sizeof(buf), "[[L%s;", class_name);
            return buf;
        }
        case TY_REF_ARRAY3: {
            static char buf[256];
            if (!class_name) return "[[[Ljava/lang/Object;";
            snprintf(buf, sizeof(buf), "[[[L%s;", class_name);
            return buf;
        }
        case TY_OBJECT: {
            static char buf[128];
            if (!class_name) return "Ljava/lang/Object;";
            snprintf(buf, sizeof(buf), "L%s;", class_name);
            return buf;
        }
        default: return "V";
    }
}

static void emit_method(Buffer *b, uint16_t access, uint16_t name, uint16_t desc,
                        uint16_t code_attr, uint16_t max_stack, uint16_t max_locals,
                        const uint8_t *code, uint16_t code_len,
                        const CgExceptionEntry *exceptions, uint16_t exception_count,
                        uint16_t smt_attr, const uint8_t *smt, uint32_t smt_len,
                        uint16_t exceptions_attr, const uint16_t *throws_cp,
                        uint16_t throws_count, uint16_t mp_attr,
                        const uint8_t *mp_data, uint32_t mp_len,
                        const uint8_t *extra_attrs, uint32_t extra_len,
                        int extra_count) {
    uint32_t nested = (smt && smt_len > 0) ? (6u + smt_len) : 0;
    uint32_t exc_bytes = (uint32_t)exception_count * 8u;
    uint16_t attr_count = (uint16_t)(1 + (throws_count > 0 ? 1 : 0) +
                                     (mp_len > 0 ? 1 : 0) + extra_count);
    buf_u2(b, access);
    buf_u2(b, name);
    buf_u2(b, desc);
    buf_u2(b, attr_count);
    buf_u2(b, code_attr);
    buf_u4(b, 12u + code_len + exc_bytes + nested);
    buf_u2(b, max_stack);
    buf_u2(b, max_locals);
    buf_u4(b, code_len);
    buf_bytes(b, code, code_len);
    buf_u2(b, exception_count);
    for (uint16_t i = 0; i < exception_count; i++) {
        buf_u2(b, exceptions[i].start_pc);
        buf_u2(b, exceptions[i].end_pc);
        buf_u2(b, exceptions[i].handler_pc);
        buf_u2(b, exceptions[i].catch_type);
    }
    if (nested) {
        buf_u2(b, 1);
        buf_u2(b, smt_attr);
        buf_u4(b, smt_len);
        buf_bytes(b, smt, smt_len);
    } else {
        buf_u2(b, 0);
    }
    if (throws_count > 0) {
        buf_u2(b, exceptions_attr);
        buf_u4(b, 2u + (uint32_t)throws_count * 2u);
        buf_u2(b, throws_count);
        for (uint16_t i = 0; i < throws_count; i++) buf_u2(b, throws_cp[i]);
    }
    if (mp_len > 0) {
        buf_u2(b, mp_attr);
        buf_u4(b, mp_len);
        buf_bytes(b, mp_data, mp_len);
    }
    if (extra_len > 0 && extra_attrs) buf_bytes(b, extra_attrs, extra_len);
}

/* 抽象方法/接口方法：没有 Code 属性；可带 Exceptions / MethodParameters / 注解属性 */
static void emit_method_no_code(Buffer *b, uint16_t access, uint16_t name,
                                uint16_t desc, uint16_t exceptions_attr,
                                const uint16_t *throws_cp, uint16_t throws_count,
                                uint16_t mp_attr, const uint8_t *mp_data,
                                uint32_t mp_len,
                                const uint8_t *extra_attrs, uint32_t extra_len,
                                int extra_count) {
    buf_u2(b, access);
    buf_u2(b, name);
    buf_u2(b, desc);
    buf_u2(b, (uint16_t)((throws_count > 0 ? 1 : 0) + (mp_len > 0 ? 1 : 0) +
                         extra_count));
    if (throws_count > 0) {
        buf_u2(b, exceptions_attr);
        buf_u4(b, 2u + (uint32_t)throws_count * 2u);
        buf_u2(b, throws_count);
        for (uint16_t i = 0; i < throws_count; i++) buf_u2(b, throws_cp[i]);
    }
    if (mp_len > 0) {
        buf_u2(b, mp_attr);
        buf_u4(b, mp_len);
        buf_bytes(b, mp_data, mp_len);
    }
    if (extra_len > 0 && extra_attrs) buf_bytes(b, extra_attrs, extra_len);
}

/* ---- StackMap 用的常量池适配 ---- */
typedef struct {
    CpItem *cp;
    int *n;
    const IrProgram *program;
    ClassLoader *loader;
} SmtCpUser;

#define SMT_HIER_MAX_IFACES 64
#define SMT_HIER_DEPTH_MAX 32

typedef struct {
    const char *super_name;
    const char *iface_names[SMT_HIER_MAX_IFACES];
    int iface_count;
    int is_interface;
    int found;
    /* 从 classpath 归档/平台目录临时反读时，名字复制到这里保证生命周期 */
    char super_buf[256];
    char iface_buf[SMT_HIER_MAX_IFACES][256];
} TypeHierarchy;

static const IrTypeDecl *local_type_decl(const IrProgram *p, const char *name) {
    if (!p || !name) return NULL;
    for (int i = 0; i < p->type_decl_count; i++) {
        if (p->type_decls[i].name && strcmp(p->type_decls[i].name, name) == 0)
            return &p->type_decls[i];
    }
    return NULL;
}

static const char *class_cp_name(const ClassFile *cf, uint16_t class_index) {
    if (!cf || class_index == 0 || class_index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[class_index];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

static int type_hierarchy_get(const IrProgram *p, ClassLoader *loader,
                              const char *name, TypeHierarchy *h) {
    memset(h, 0, sizeof(*h));
    if (!name || name[0] == '[' || strcmp(name, "java/lang/Object") == 0) {
        h->found = 1;
        h->super_name = NULL;
        return 0;
    }

    const IrTypeDecl *local = local_type_decl(p, name);
    if (local) {
        h->found = 1;
        h->is_interface = local->is_interface;
        h->super_name = local->super_name ? local->super_name : "java/lang/Object";
        for (int i = 0; i < local->iface_count && i < SMT_HIER_MAX_IFACES; i++)
            h->iface_names[h->iface_count++] = local->ifaces[i];
        return 0;
    }

    if (!loader) {
        /* 未加载到（例如 -cp 上只有 jar/jmod）：直接按编译期 classpath 反读 */
        if (p && p->classpath && p->classpath[0]) {
            uint8_t *bytes = NULL;
            size_t blen = 0;
            if (cp_read_class(p->classpath, name, &bytes, &blen) == 0) {
                ClassFile cf;
                if (cf_read(bytes, blen, &cf) == 0) {
                    h->found = 1;
                    h->is_interface = (cf.access_flags & ACC_INTERFACE) != 0;
                    const char *sup = class_cp_name(&cf, cf.super_class);
                    if (sup) {
                        snprintf(h->super_buf, sizeof(h->super_buf), "%s", sup);
                        h->super_name = h->super_buf;
                    } else if (strcmp(name, "java/lang/Object") != 0) {
                        h->super_name = "java/lang/Object";
                    }
                    for (uint16_t i = 0; i < cf.interfaces_count &&
                                         h->iface_count < SMT_HIER_MAX_IFACES; i++) {
                        const char *iname = class_cp_name(&cf, cf.interfaces[i]);
                        if (!iname) continue;
                        snprintf(h->iface_buf[h->iface_count],
                                 sizeof(h->iface_buf[0]), "%s", iname);
                        h->iface_names[h->iface_count] =
                            h->iface_buf[h->iface_count];
                        h->iface_count++;
                    }
                    cf_free(&cf);
                    free(bytes);
                    return 0;
                }
                free(bytes);
            }
        }
        return -1;
    }
    LoadedClass *lc = loader->load(loader, name);
    if (!lc) {
        if (p && p->classpath && p->classpath[0]) {
            uint8_t *bytes = NULL;
            size_t blen = 0;
            if (cp_read_class(p->classpath, name, &bytes, &blen) == 0) {
                ClassFile cf;
                if (cf_read(bytes, blen, &cf) == 0) {
                    h->found = 1;
                    h->is_interface = (cf.access_flags & ACC_INTERFACE) != 0;
                    const char *sup = class_cp_name(&cf, cf.super_class);
                    if (sup) {
                        snprintf(h->super_buf, sizeof(h->super_buf), "%s", sup);
                        h->super_name = h->super_buf;
                    } else if (strcmp(name, "java/lang/Object") != 0) {
                        h->super_name = "java/lang/Object";
                    }
                    for (uint16_t i = 0; i < cf.interfaces_count &&
                                         h->iface_count < SMT_HIER_MAX_IFACES; i++) {
                        const char *iname = class_cp_name(&cf, cf.interfaces[i]);
                        if (!iname) continue;
                        snprintf(h->iface_buf[h->iface_count],
                                 sizeof(h->iface_buf[0]), "%s", iname);
                        h->iface_names[h->iface_count] =
                            h->iface_buf[h->iface_count];
                        h->iface_count++;
                    }
                    cf_free(&cf);
                    free(bytes);
                    return 0;
                }
                free(bytes);
            }
        }
        return -1;
    }

    h->found = 1;
    h->is_interface = (lc->cf.access_flags & ACC_INTERFACE) != 0;
    h->super_name = class_cp_name(&lc->cf, lc->cf.super_class);
    if (!h->super_name && strcmp(name, "java/lang/Object") != 0)
        h->super_name = "java/lang/Object";
    for (uint16_t i = 0; i < lc->cf.interfaces_count &&
                        h->iface_count < SMT_HIER_MAX_IFACES; i++) {
        const char *iname = class_cp_name(&lc->cf, lc->cf.interfaces[i]);
        if (iname) h->iface_names[h->iface_count++] = iname;
    }
    return 0;
}

/* 数组描述符的组件名：'[Lfoo;' → 'foo'，'[[I' → '[I'；原始组件返回 -1。 */
static int type_desc_component_name(const char *comp, char *out, size_t cap) {
    if (!comp || !out || cap == 0) return -1;
    if (comp[0] == '[') {
        size_t n = strlen(comp);
        if (n + 1 > cap) return -1;
        memcpy(out, comp, n + 1);
        return 0;
    }
    if (comp[0] == 'L') {
        size_t n = strlen(comp);
        if (n < 3 || comp[n - 1] != ';' || n - 2 >= cap) return -1;
        memcpy(out, comp + 1, n - 2);
        out[n - 2] = 0;
        return 0;
    }
    return -1;
}

static int type_is_subtype(const IrProgram *p, ClassLoader *loader,
                           const char *src, const char *dst, int depth) {
    if (!src || !dst || depth > SMT_HIER_DEPTH_MAX) return 0;
    if (strcmp(src, dst) == 0) return 1;
    if (strcmp(dst, "java/lang/Object") == 0) return 1;

    if (src[0] == '[') {
        if (strcmp(dst, "java/lang/Cloneable") == 0 ||
            strcmp(dst, "java/io/Serializable") == 0)
            return 1;
        if (dst[0] != '[') return 0;
        char sn[512], dn[512];
        if (type_desc_component_name(src + 1, sn, sizeof(sn)) != 0 ||
            type_desc_component_name(dst + 1, dn, sizeof(dn)) != 0)
            return 0;
        return type_is_subtype(p, loader, sn, dn, depth + 1);
    }
    if (dst[0] == '[') return 0;

    TypeHierarchy h;
    if (type_hierarchy_get(p, loader, src, &h) != 0 || !h.found) return 0;
    if (h.super_name &&
        type_is_subtype(p, loader, h.super_name, dst, depth + 1))
        return 1;
    for (int i = 0; i < h.iface_count; i++) {
        if (type_is_subtype(p, loader, h.iface_names[i], dst, depth + 1))
            return 1;
    }
    return 0;
}

static void type_add_interface_name(const char *name, const char **names,
                                    int *count, int cap) {
    if (!name || *count >= cap) return;
    for (int i = 0; i < *count; i++) {
        if (strcmp(names[i], name) == 0) return;
    }
    names[(*count)++] = name;
}

static int type_collect_interfaces(const IrProgram *p, ClassLoader *loader,
                                   const char *name,
                                   const char **names, int *count, int cap,
                                   int depth) {
    if (!name || depth > SMT_HIER_DEPTH_MAX || *count >= cap) return 0;
    if (strcmp(name, "java/lang/Object") == 0) return 0;

    /* 数组的 JVM 验证类层次只暴露 Object / Cloneable / Serializable。 */
    if (name[0] == '[') {
        type_add_interface_name("java/lang/Cloneable", names, count, cap);
        type_add_interface_name("java/io/Serializable", names, count, cap);
        return 0;
    }

    for (int i = 0; i < *count; i++) {
        if (strcmp(names[i], name) == 0) return 0;
    }

    TypeHierarchy h;
    if (type_hierarchy_get(p, loader, name, &h) != 0) return 0;

    if (h.is_interface && *count < cap) names[(*count)++] = name;
    for (int i = 0; i < h.iface_count; i++)
        type_collect_interfaces(p, loader, h.iface_names[i], names, count, cap,
                                depth + 1);
    if (h.super_name)
        type_collect_interfaces(p, loader, h.super_name, names, count, cap,
                                depth + 1);
    return 0;
}

/* 在两侧的公共接口闭包中取唯一极大特化接口；多个不可比较的极大接口
   对应 JLS 交叉类型，验证帧无法直接表示，返回 -1 由调用方回退到较宽类型。 */
static int type_common_max_interface(const IrProgram *p, ClassLoader *loader,
                                     const char *left, const char *right,
                                     char *out, size_t out_cap) {
    const char *left_ifaces[SMT_HIER_MAX_IFACES];
    int left_count = 0;
    type_collect_interfaces(p, loader, left, left_ifaces, &left_count,
                            SMT_HIER_MAX_IFACES, 0);

    const char *common[SMT_HIER_MAX_IFACES];
    int common_count = 0;
    for (int i = 0; i < left_count; i++) {
        const char *cand = left_ifaces[i];
        if (strcmp(cand, "java/lang/Object") == 0) continue;
        if (!type_is_subtype(p, loader, right, cand, 0)) continue;
        type_add_interface_name(cand, common, &common_count,
                                SMT_HIER_MAX_IFACES);
    }

    const char *best = NULL;
    int multiple = 0;
    for (int i = 0; i < common_count; i++) {
        int dominated = 0;
        for (int j = 0; j < common_count; j++) {
            if (i == j || strcmp(common[j], common[i]) == 0) continue;
            if (type_is_subtype(p, loader, common[j], common[i], 0)) {
                dominated = 1;
                break;
            }
        }
        if (dominated) continue;
        if (!best) {
            best = common[i];
        } else if (strcmp(best, common[i]) != 0) {
            multiple = 1;
            break;
        }
    }
    if (!best || multiple) return -1;
    if (strlen(best) + 1 > out_cap) return -1;
    snprintf(out, out_cap, "%s", best);
    return 0;
}

static int type_common_reference(const IrProgram *p, ClassLoader *loader,
                                const char *left, const char *right,
                                char *out, size_t out_cap) {
    if (!left || !right || !out || out_cap == 0) return -1;

    if (type_is_subtype(p, loader, left, right, 0)) {
        if (strlen(right) + 1 > out_cap) return -1;
        snprintf(out, out_cap, "%s", right);
        return 0;
    }
    if (type_is_subtype(p, loader, right, left, 0)) {
        if (strlen(left) + 1 > out_cap) return -1;
        snprintf(out, out_cap, "%s", left);
        return 0;
    }

    /* 数组与数组：仅当两侧组件都是引用类型（含数组）时按组件 lub 构造
       covariant 数组类型；原始组件不同、或数组与非数组则回退 Object。 */
    if (left[0] == '[' && right[0] == '[') {
        char lc[512], rc[512], comp[512], buf[1024];
        if (type_desc_component_name(left + 1, lc, sizeof(lc)) == 0 &&
            type_desc_component_name(right + 1, rc, sizeof(rc)) == 0 &&
            type_common_reference(p, loader, lc, rc, comp, sizeof(comp)) == 0) {
            if (comp[0] == '[')
                snprintf(buf, sizeof(buf), "[%s", comp);
            else
                snprintf(buf, sizeof(buf), "[L%s;", comp);
            if (strlen(buf) + 1 <= out_cap) {
                snprintf(out, out_cap, "%s", buf);
                return 0;
            }
        }
        snprintf(out, out_cap, "java/lang/Object");
        return 0;
    }
    if (left[0] == '[' || right[0] == '[') {
        snprintf(out, out_cap, "java/lang/Object");
        return 0;
    }

    TypeHierarchy hl, hr;
    int left_is_class =
        type_hierarchy_get(p, loader, left, &hl) == 0 && hl.found &&
        !hl.is_interface;
    int right_is_class =
        type_hierarchy_get(p, loader, right, &hr) == 0 && hr.found &&
        !hr.is_interface;

    if (left_is_class && right_is_class) {
        const char *cur = left;
        int depth = 0;
        while (cur && depth++ <= SMT_HIER_DEPTH_MAX) {
            if (strcmp(cur, "java/lang/Object") != 0 &&
                type_is_subtype(p, loader, right, cur, 0)) {
                snprintf(out, out_cap, "%s", cur);
                return 0;
            }
            TypeHierarchy hc;
            if (type_hierarchy_get(p, loader, cur, &hc) != 0 || !hc.super_name)
                break;
            cur = hc.super_name;
        }
    }

    /* 两个类仅共享 Object 时，在共同接口中取极大特化代表；仍有多个不可比较
       的极大接口时退回 Object（交叉类型留待后续切片）。 */
    char iface[512];
    if (type_common_max_interface(p, loader, left, right, iface,
                                  sizeof(iface)) == 0) {
        snprintf(out, out_cap, "%s", iface);
        return 0;
    }

    snprintf(out, out_cap, "java/lang/Object");
    return 0;
}

static uint8_t smt_get_tag(SmtCp *cp, uint16_t index) {
    SmtCpUser *u = cp->userdata;
    if (!u || index == 0 || index >= (uint16_t)(*u->n)) return 0;
    return u->cp[index].tag;
}

static uint16_t smt_get_a(SmtCp *cp, uint16_t index) {
    SmtCpUser *u = cp->userdata;
    if (!u || index == 0 || index >= (uint16_t)(*u->n)) return 0;
    return u->cp[index].a;
}

static uint16_t smt_get_b(SmtCp *cp, uint16_t index) {
    SmtCpUser *u = cp->userdata;
    if (!u || index == 0 || index >= (uint16_t)(*u->n)) return 0;
    return u->cp[index].b;
}

static const char *smt_get_utf8(SmtCp *cp, uint16_t index) {
    SmtCpUser *u = cp->userdata;
    if (!u || index == 0 || index >= (uint16_t)(*u->n)) return NULL;
    if (u->cp[index].tag != 1) return NULL;
    return u->cp[index].text;
}

static uint16_t smt_ensure_class(SmtCp *cp, const char *binary_name) {
    SmtCpUser *u = cp->userdata;
    if (!u || !binary_name) return 0;
    return cp_class(u->cp, u->n, binary_name);
}

static int smt_common_reference(SmtCp *cp, const char *left, const char *right,
                               char *out, size_t out_cap) {
    SmtCpUser *u = cp->userdata;
    if (!u) return -1;
    return type_common_reference(u->program, u->loader, left, right,
                                 out, out_cap);
}

static uint16_t cp_long(CpItem *cp, int *n, int64_t v) {
    for (int i = 1; i < *n; i++) {
        if (cp[i].tag == 5 && cp[i].i64 == v) return (uint16_t)i;
    }
    if (*n + 1 >= CP_MAX) return 0;
    uint16_t idx = (uint16_t)(*n)++;
    cp[idx].tag = 5;
    cp[idx].a = 0;
    cp[idx].b = 0;
    cp[idx].text = NULL;
    cp[idx].i64 = v;
    /* JVMS：Long/Double 占两项，下一槽空着 */
    cp[*n].tag = 0;
    cp[*n].a = 0;
    cp[*n].b = 0;
    cp[*n].text = NULL;
    cp[*n].i64 = 0;
    (*n)++;
    return idx;
}

static void emit_long_push(CpItem *cp, int *n, Buffer *code, int64_t v) {
    if (v == 0) {
        buf_u1(code, 0x09); /* lconst_0 */
        return;
    }
    if (v == 1) {
        buf_u1(code, 0x0a); /* lconst_1 */
        return;
    }
    uint16_t idx = cp_long(cp, n, v);
    buf_u1(code, 0x14); /* ldc2_w */
    buf_u2(code, idx);
}

static uint32_t float_bits(float v) {
    uint32_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static uint16_t cp_float(CpItem *cp, int *n, float v) {
    uint32_t bits = float_bits(v);
    uint16_t hi = (uint16_t)(bits >> 16);
    uint16_t lo = (uint16_t)(bits & 0xffffu);
    for (int i = 1; i < *n; i++) {
        if (cp[i].tag == 4 && cp[i].a == hi && cp[i].b == lo) return (uint16_t)i;
    }
    return cp_add(cp, n, 4, hi, lo, NULL);
}

static void emit_float_push(CpItem *cp, int *n, Buffer *code, float v) {
    if (v == 0.0f) {
        buf_u1(code, 0x0b); /* fconst_0 */
        return;
    }
    if (v == 1.0f) {
        buf_u1(code, 0x0c); /* fconst_1 */
        return;
    }
    if (v == 2.0f) {
        buf_u1(code, 0x0d); /* fconst_2 */
        return;
    }
    uint16_t idx = cp_float(cp, n, v);
    if (idx > 255) {
        buf_u1(code, 0x13); /* ldc_w */
        buf_u2(code, idx);
    } else {
        buf_u1(code, 0x12); /* ldc */
        buf_u1(code, (uint8_t)idx);
    }
}

static uint16_t cp_double(CpItem *cp, int *n, double v) {
    int64_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    for (int i = 1; i < *n; i++) {
        if (cp[i].tag == 6 && cp[i].i64 == bits) return (uint16_t)i;
    }
    if (*n + 1 >= CP_MAX) return 0;
    uint16_t idx = (uint16_t)(*n)++;
    cp[idx].tag = 6;
    cp[idx].a = 0;
    cp[idx].b = 0;
    cp[idx].text = NULL;
    cp[idx].i64 = bits;
    /* JVMS：Long/Double 占两项，下一槽空着 */
    cp[*n].tag = 0;
    cp[*n].a = 0;
    cp[*n].b = 0;
    cp[*n].text = NULL;
    cp[*n].i64 = 0;
    (*n)++;
    return idx;
}

static void emit_double_push(CpItem *cp, int *n, Buffer *code, double v) {
    if (v == 0.0) {
        buf_u1(code, 0x0e); /* dconst_0 */
        return;
    }
    if (v == 1.0) {
        buf_u1(code, 0x0f); /* dconst_1 */
        return;
    }
    uint16_t idx = cp_double(cp, n, v);
    buf_u1(code, 0x14); /* ldc2_w */
    buf_u2(code, idx);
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
        buf_u1(code, idx > 255 ? 0x13 : 0x12);   /* ldc_w / ldc */
        if (idx > 255) buf_u2(code, idx);
        else buf_u1(code, (uint8_t)idx);
    }
}

typedef struct {
    CpItem *cp;
    int *n;
    const char *class_name;
    uint16_t field_ref;
    uint16_t field_err_ref;
    /* BootstrapMethods：invokedynamic 的引导方法表 */
    struct BootEntry { uint16_t method_ref; uint16_t arg_count; uint16_t *args; } *boots;
    int boot_count;
    int boot_cap;
} CgCtx;

/* Java 9 之后 javac 用 StringConcatFactory 而不是 StringBuilder 拼字符串 */
#define BSM_CONCAT_DESC                                                        \
    "(Ljava/lang/invoke/MethodHandles$Lookup;Ljava/lang/String;"               \
    "Ljava/lang/invoke/MethodType;Ljava/lang/String;[Ljava/lang/Object;)"      \
    "Ljava/lang/invoke/CallSite;"

/* LambdaMetafactory.metafactory 的固定签名 */
#define BSM_LAMBDA_DESC                                                        \
    "(Ljava/lang/invoke/MethodHandles$Lookup;Ljava/lang/String;"               \
    "Ljava/lang/invoke/MethodType;Ljava/lang/invoke/MethodType;"               \
    "Ljava/lang/invoke/MethodHandle;Ljava/lang/invoke/MethodType;)"            \
    "Ljava/lang/invoke/CallSite;"

static void push_int_cb(void *ctx, int32_t value, Buffer *code) {
    CgCtx *c = ctx;
    emit_int_push(c->cp, c->n, code, value);
}

static void push_long_cb(void *ctx, int64_t value, Buffer *code) {
    CgCtx *c = ctx;
    emit_long_push(c->cp, c->n, code, value);
}

static void push_float_cb(void *ctx, float value, Buffer *code) {
    CgCtx *c = ctx;
    emit_float_push(c->cp, c->n, code, value);
}

static void push_double_cb(void *ctx, double value, Buffer *code) {
    CgCtx *c = ctx;
    emit_double_push(c->cp, c->n, code, value);
}

static void push_string_cb(void *ctx, const char *text, Buffer *code) {
    CgCtx *c = ctx;
    uint16_t idx = cp_string(c->cp, c->n, text);
    if (!idx) {
        fprintf(stderr, "csgc: constant pool overflow\n");
        return;
    }
    /* 常量池超过 255 后 ldc 的下标放不下，换 ldc_w（javac 同样自动切换） */
    if (idx > 255) {
        buf_u1(code, 0x13);
        buf_u2(code, idx);
    } else {
        buf_u1(code, 0x12);
        buf_u1(code, (uint8_t)idx);
    }
}

static void push_class_cb(void *ctx, const char *binary_name, Buffer *code) {
    CgCtx *c = ctx;
    /* 基本类型 / void：与 javac 一致，getstatic Wrapper.TYPE，不用 ldc "I" */
    static const struct {
        const char *bin;
        const char *owner;
    } prims[] = {
        {"I", "java/lang/Integer"}, {"J", "java/lang/Long"},
        {"F", "java/lang/Float"},   {"D", "java/lang/Double"},
        {"Z", "java/lang/Boolean"}, {"B", "java/lang/Byte"},
        {"C", "java/lang/Character"}, {"S", "java/lang/Short"},
        {"V", "java/lang/Void"},
    };
    if (binary_name) {
        for (size_t i = 0; i < sizeof(prims) / sizeof(prims[0]); i++) {
            if (strcmp(binary_name, prims[i].bin) == 0) {
                uint16_t fr = cp_fieldref(c->cp, c->n, prims[i].owner, "TYPE",
                                          "Ljava/lang/Class;");
                if (!fr) {
                    fprintf(stderr, "csgc: constant pool overflow\n");
                    return;
                }
                buf_u1(code, 0xb2); /* getstatic */
                buf_u2(code, fr);
                return;
            }
        }
    }
    uint16_t idx = cp_class(c->cp, c->n, binary_name);
    if (!idx) {
        fprintf(stderr, "csgc: constant pool overflow\n");
        return;
    }
    if (idx > 255) {
        buf_u1(code, 0x13);
        buf_u2(code, idx);
    } else {
        buf_u1(code, 0x12);
        buf_u1(code, (uint8_t)idx);
    }
}

static void ensure_print_refs(CgCtx *c) {
    if (!c->field_ref) {
        c->field_ref = cp_fieldref(c->cp, c->n, "java/lang/System", "out", "Ljava/io/PrintStream;");
    }
}

static void getstatic_out_cb(void *ctx, Buffer *code, int which) {
    CgCtx *c = ctx;
    /* out / err 各自按需建 Fieldref，避免为没用到的流塞常量池条目 */
    if (which) {
        if (!c->field_err_ref) {
            c->field_err_ref = cp_fieldref(c->cp, c->n, "java/lang/System", "err",
                                           "Ljava/io/PrintStream;");
        }
    }
    else {
        ensure_print_refs(c);
    }
    buf_u1(code, 0xb2);
    buf_u2(code, which ? c->field_err_ref : c->field_ref);
}

/* print / println 的同族引用：名字随 no_newline 变，描述符随值类型变 */
static void invoke_println_cb(void *ctx, Buffer *code, IrType type, int no_newline) {
    CgCtx *c = ctx;
    ensure_print_refs(c);
    const char *name = no_newline ? "print" : "println";
    const char *desc = "()V";
    if (type == TY_INT || type == TY_BYTE || type == TY_SHORT) desc = "(I)V";
    else if (type == TY_LONG) desc = "(J)V";
    else if (type == TY_FLOAT) desc = "(F)V";
    else if (type == TY_DOUBLE) desc = "(D)V";
    else if (type == TY_STRING) desc = "(Ljava/lang/String;)V";
    else if (type == TY_OBJECT) desc = "(Ljava/lang/Object;)V";
    else if (type == TY_BOOL) desc = "(Z)V";
    else if (type == TY_CHAR) desc = "(C)V";
    uint16_t ref = cp_methodref(c->cp, c->n, "java/io/PrintStream", name, desc);
    buf_u1(code, 0xb6);
    buf_u2(code, ref);
}

static void invoke_static_cb(void *ctx, Buffer *code, const char *owner,
                             const char *name, const char *desc, int owner_iface) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    /* 接口静态方法的引用是 InterfaceMethodref（JVMS 4.4.2） */
    uint16_t ref = owner_iface ? cp_ifacemethodref(c->cp, c->n, owner, name, desc)
                               : cp_methodref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb8);
    buf_u2(code, ref);
}

static void new_array_cb(void *ctx, Buffer *code, IrType elem_type, const char *elem_cls,
                         int alloc_dims, int rank) {
    CgCtx *c = ctx;
    if (rank >= 2) {
        char abuf[256];
        const char *aname = "[[Ljava/lang/String;";
        const char *prefix = rank >= 3 ? "[[[" : "[[";
        switch (elem_type) {
            case TY_INT: aname = rank >= 3 ? "[[[I" : "[[I"; break;
            case TY_LONG: aname = rank >= 3 ? "[[[J" : "[[J"; break;
            case TY_FLOAT: aname = rank >= 3 ? "[[[F" : "[[F"; break;
            case TY_DOUBLE: aname = rank >= 3 ? "[[[D" : "[[D"; break;
            case TY_BYTE: aname = rank >= 3 ? "[[[B" : "[[B"; break;
            case TY_CHAR: aname = rank >= 3 ? "[[[C" : "[[C"; break;
            case TY_SHORT: aname = rank >= 3 ? "[[[S" : "[[S"; break;
            case TY_BOOL: aname = elem_cls && elem_cls[0] ? elem_cls : (rank >= 3 ? "[[[Z" : "[[Z"); break;
            case TY_STRING:
                aname = rank >= 3 ? "[[[Ljava/lang/String;" : "[[Ljava/lang/String;";
                break;
            case TY_OBJECT: {
                const char *comp = elem_cls && elem_cls[0] ? elem_cls : "java/lang/Object";
                if (strcmp(comp, "java/lang/String") == 0) {
                    aname = rank >= 3 ? "[[[Ljava/lang/String;" : "[[Ljava/lang/String;";
                } else {
                    snprintf(abuf, sizeof(abuf), "%sL%s;", prefix, comp);
                    aname = abuf;
                }
                break;
            }
            default: break;
        }
        uint16_t cls = cp_class(c->cp, c->n, aname);
        buf_u1(code, 0xc5);            /* multianewarray */
        buf_u2(code, cls);
        /* 矩形 dims=rank；锯齿只压已给出的尺寸维，dimensions=alloc_dims */
        if (alloc_dims < 1) alloc_dims = 1;
        if (alloc_dims > rank) alloc_dims = rank;
        if (alloc_dims > 3) alloc_dims = 3;
        buf_u1(code, (uint8_t)alloc_dims);
        return;
    }
    uint8_t atype = 0;
    switch (elem_type) {
        case TY_INT: atype = 10; break;   /* T_INT */
        case TY_LONG: atype = 11; break;  /* T_LONG */
        case TY_FLOAT: atype = 6; break;  /* T_FLOAT */
        case TY_DOUBLE: atype = 7; break; /* T_DOUBLE */
        case TY_BYTE: atype = 8; break;   /* T_BYTE */
        case TY_CHAR: atype = 5; break;   /* T_CHAR */
        case TY_SHORT: atype = 9; break;  /* T_SHORT */
        case TY_BOOL: atype = 4; break;   /* T_BOOLEAN */
        default: break;
    }
    if (atype) {
        buf_u1(code, 0xbc);            /* newarray */
        buf_u1(code, atype);
        return;
    }
    const char *ename = "java/lang/String";
    if (elem_type == TY_OBJECT) {
        ename = elem_cls && elem_cls[0] ? elem_cls : "java/lang/Object";
    } else if (elem_type == TY_STRING) {
        ename = "java/lang/String";
    }
    uint16_t cls = cp_class(c->cp, c->n, ename);
    buf_u1(code, 0xbd);            /* anewarray */
    buf_u2(code, cls);
}

static void getstatic_field_cb(void *ctx, Buffer *code, const char *owner,
                               const char *name, const char *desc) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = cp_fieldref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb2);
    buf_u2(code, ref);
}

static void putstatic_field_cb(void *ctx, Buffer *code, const char *owner,
                               const char *name, const char *desc) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = cp_fieldref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb3);
    buf_u2(code, ref);
}

static void new_object_cb(void *ctx, Buffer *code, const char *class_name) {
    CgCtx *c = ctx;
    if (!class_name) return;
    uint16_t cls = cp_class(c->cp, c->n, class_name);
    buf_u1(code, 0xbb);
    buf_u2(code, cls);
}

static void checkcast_cb(void *ctx, Buffer *code, const char *binary_name) {
    CgCtx *c = ctx;
    if (!binary_name) return;
    uint16_t cls = cp_class(c->cp, c->n, binary_name);
    buf_u1(code, 0xc0);
    buf_u2(code, cls);
}

static void instanceof_cb(void *ctx, Buffer *code, const char *binary_name) {
    CgCtx *c = ctx;
    if (!binary_name) return;
    uint16_t cls = cp_class(c->cp, c->n, binary_name);
    buf_u1(code, 0xc1);
    buf_u2(code, cls);
}

/* invokespecial：index 是 Methodref，或者当 owner 是接口时是
   InterfaceMethodref（I.super.m()，JVMS 4.4.2） */
static void invokespecial_cb(void *ctx, Buffer *code, const char *owner,
                             const char *name, const char *desc,
                             int owner_iface) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = owner_iface ? cp_ifacemethodref(c->cp, c->n, owner, name, desc)
                               : cp_methodref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb7);
    buf_u2(code, ref);
}

static void invokevirtual_cb(void *ctx, Buffer *code, const char *owner,
                             const char *name, const char *desc) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = cp_methodref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb6);
    buf_u2(code, ref);
}

/* invokeinterface：index(2) + count(1) + 0(1)。count 是「参数槽数 + 1」，
   含接收者；JVMS 6.5 规定它必须与描述符一致，且第 4 个字节恒为 0。 */
static void invoke_interface_cb(void *ctx, Buffer *code, const char *owner,
                                const char *name, const char *desc, int count) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = cp_ifacemethodref(c->cp, c->n, owner, name, desc);
    if (count < 1) count = 1;
    if (count > 255) count = 255;
    buf_u1(code, 0xb9);
    buf_u2(code, ref);
    buf_u1(code, (uint8_t)count);
    buf_u1(code, 0);
}

static void getfield_cb(void *ctx, Buffer *code, const char *owner,
                        const char *name, const char *desc) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = cp_fieldref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb4);
    buf_u2(code, ref);
}

static void putfield_cb(void *ctx, Buffer *code, const char *owner,
                        const char *name, const char *desc) {
    CgCtx *c = ctx;
    if (!owner || !name || !desc) return;
    uint16_t ref = cp_fieldref(c->cp, c->n, owner, name, desc);
    buf_u1(code, 0xb5);
    buf_u2(code, ref);
}

/* 登记一条 BootstrapMethods：完全相同的方法句柄 + 参数序列复用同一条 */
static uint16_t add_bootstrap(CgCtx *c, uint16_t method_ref, uint16_t recipe,
                              const uint16_t *extra, int extra_count) {
    for (int i = 0; i < c->boot_count; i++) {
        struct BootEntry *e = &c->boots[i];
        if (e->method_ref != method_ref || e->arg_count != (uint16_t)(extra_count + 1))
            continue;
        if (e->args[0] != recipe) continue;
        int same = 1;
        for (int k = 0; k < extra_count; k++) {
            if (e->args[k + 1] != extra[k]) { same = 0; break; }
        }
        if (same) return (uint16_t)i;
    }
    if (c->boot_count >= c->boot_cap) {
        int cap = c->boot_cap ? c->boot_cap * 2 : 8;
        void *tmp = realloc(c->boots, (size_t)cap * sizeof(*c->boots));
        if (!tmp) {
            fprintf(stderr, "csgc: out of memory in BootstrapMethods\n");
            return 0;
        }
        c->boots = tmp;
        c->boot_cap = cap;
    }
    struct BootEntry *e = &c->boots[c->boot_count];
    e->method_ref = method_ref;
    e->arg_count = (uint16_t)(extra_count + 1);
    e->args = malloc((size_t)e->arg_count * sizeof(uint16_t));
    if (!e->args) {
        fprintf(stderr, "csgc: out of memory in BootstrapMethods\n");
        return 0;
    }
    e->args[0] = recipe;
    for (int k = 0; k < extra_count; k++) e->args[k + 1] = extra[k];
    return (uint16_t)c->boot_count++;
}

static void free_boots(CgCtx *c) {
    for (int i = 0; i < c->boot_count; i++) free(c->boots[i].args);
    free(c->boots);
    c->boots = NULL;
    c->boot_count = 0;
    c->boot_cap = 0;
}

/* 字符串拼接 → invokedynamic + StringConcatFactory.makeConcatWithConstants */
static uint16_t class_cp_index_cb(void *ctx, const char *binary_name) {
    CgCtx *c = ctx;
    if (!c || !binary_name) return 0;
    return cp_class(c->cp, c->n, binary_name);
}

static void invoke_dynamic_concat_cb(void *ctx, Buffer *code, const char *desc,
                                     const char *recipe, int recipe_len,
                                     const char *const *consts, int const_count) {
    CgCtx *c = ctx;
    if (!desc || !recipe || const_count > 15) {
        fprintf(stderr, "csgc: invalid string concat call site\n");
        return;
    }
    uint16_t mref = cp_methodref(c->cp, c->n, "java/lang/invoke/StringConcatFactory",
                                 "makeConcatWithConstants", BSM_CONCAT_DESC);
    uint16_t handle = cp_method_handle(c->cp, c->n, 6 /* REF_invokeStatic */, mref);
    uint16_t rcp = cp_string_n(c->cp, c->n, recipe, (size_t)recipe_len);
    uint16_t extra[15];
    for (int i = 0; i < const_count; i++) {
        extra[i] = cp_string(c->cp, c->n, consts[i]);
    }
    uint16_t bsm = add_bootstrap(c, handle, rcp, extra, const_count);
    uint16_t nat = cp_nat(c->cp, c->n, "makeConcatWithConstants", desc);
    uint16_t indy = cp_invoke_dynamic(c->cp, c->n, bsm, nat);
    if (!rcp || !indy) {
        fprintf(stderr, "csgc: constant pool overflow\n");
        return;
    }
    buf_u1(code, 0xba);
    buf_u2(code, indy);
    buf_u1(code, 0); /* JVMS：这两个字节必须为 0 */
    buf_u1(code, 0);
}

/* lambda / 方法引用 → invokedynamic + LambdaMetafactory.metafactory */
static void invoke_dynamic_lambda_cb(void *ctx, Buffer *code, const char *iface,
                                     const char *sam_name, const char *sam_desc,
                                     const char *inst_desc,
                                     const char *indy_desc, const char *impl_owner,
                                     const char *impl_name, const char *impl_desc,
                                     int ref_kind, int impl_owner_iface) {
    CgCtx *c = ctx;
    if (!iface || !sam_name || !sam_desc || !inst_desc || !indy_desc ||
        !impl_owner || !impl_name || !impl_desc ||
        ref_kind < 1 || ref_kind > 9) {
        fprintf(stderr, "csgc: invalid lambda call site\n");
        return;
    }
    uint16_t bsm_ref = cp_methodref(c->cp, c->n, "java/lang/invoke/LambdaMetafactory",
                                    "metafactory", BSM_LAMBDA_DESC);
    uint16_t bsm_handle = cp_method_handle(c->cp, c->n, 6 /* REF_invokeStatic */,
                                           bsm_ref);
    uint16_t sam_type = cp_method_type(c->cp, c->n, sam_desc);
    uint16_t inst_type = cp_method_type(c->cp, c->n, inst_desc);
    uint16_t impl_ref = (ref_kind == 9 || impl_owner_iface)
                            ? cp_ifacemethodref(c->cp, c->n, impl_owner, impl_name,
                                                impl_desc)
                            : cp_methodref(c->cp, c->n, impl_owner, impl_name,
                                           impl_desc);
    uint16_t impl_handle = cp_method_handle(c->cp, c->n, (uint8_t)ref_kind, impl_ref);
    uint16_t extra[2] = { impl_handle, inst_type };
    uint16_t bsm = add_bootstrap(c, bsm_handle, sam_type, extra, 2);
    uint16_t nat = cp_nat(c->cp, c->n, sam_name, indy_desc);
    uint16_t indy = cp_invoke_dynamic(c->cp, c->n, bsm, nat);
    if (!bsm_ref || !bsm_handle || !sam_type || !inst_type || !impl_ref ||
        !impl_handle || !nat || !indy) {
        fprintf(stderr, "csgc: constant pool overflow\n");
        return;
    }
    buf_u1(code, 0xba);
    buf_u2(code, indy);
    buf_u1(code, 0);
    buf_u1(code, 0);
}

/* AstAccess/IrAccess → class 文件的 access_flags 位 */
static uint16_t access_bits(int access) {
    switch (access) {
        case IR_ACCESS_PUBLIC: return ACC_PUBLIC;
        case IR_ACCESS_PROTECTED: return ACC_PROTECTED;
        case IR_ACCESS_PRIVATE: return ACC_PRIVATE;
        default: return 0;   /* 包可见：三个访问位都不置 */
    }
}

static int ir_has_method(const IrProgram *p, const char *name) {
    if (!p || !name) return 0;
    for (int i = 0; i < p->method_count; i++) {
        if (p->methods[i].name && strcmp(p->methods[i].name, name) == 0) return 1;
    }
    return 0;
}

/* ---------- 注解属性编码（RuntimeVisible/Invisible[Parameter]Annotations、AnnotationDefault） ---------- */
typedef struct {
    Buffer data;
    int count;
} AnnAttrPack;

static void annpack_init(AnnAttrPack *pk) {
    memset(pk, 0, sizeof(*pk));
    buf_init(&pk->data);
}

static void annpack_free(AnnAttrPack *pk) {
    if (pk && pk->data.data) buf_free(&pk->data);
}

static uint16_t cp_anno_int(CpItem *cp, int *n, int32_t v) {
    return cp_add(cp, n, 3, (uint16_t)((uint32_t)v >> 16),
                  (uint16_t)((uint32_t)v & 0xffffu), NULL);
}

static void anno_emit_body(Buffer *b, const IrAnno *a, CpItem *cp, int *n);

static void anno_emit_value(Buffer *b, const IrAnnoValue *v, CpItem *cp, int *n) {
    if (!v) return;
    char tag = v->tag ? v->tag : 'I';
    buf_u1(b, (uint8_t)tag);
    switch (tag) {
        case 'B': case 'C': case 'I': case 'S': case 'Z':
            buf_u2(b, cp_anno_int(cp, n, v->i));
            break;
        case 'J':
            buf_u2(b, cp_long(cp, n, v->l));
            break;
        case 'F':
            buf_u2(b, cp_float(cp, n, v->f));
            break;
        case 'D':
            buf_u2(b, cp_double(cp, n, v->d));
            break;
        case 's':
            buf_u2(b, cp_utf8(cp, n, v->str ? v->str : ""));
            break;
        case 'e':
            buf_u2(b, cp_utf8(cp, n, v->str ? v->str : "Ljava/lang/Object;"));
            buf_u2(b, cp_utf8(cp, n, v->name ? v->name : ""));
            break;
        case 'c': {
            const char *s = v->str ? v->str : "java/lang/Object";
            char desc[520];
            if (s[0] == '[' || (s[0] == 'L' && strchr(s, ';'))) {
                snprintf(desc, sizeof(desc), "%s", s);
            } else {
                snprintf(desc, sizeof(desc), "L%s;", s);
            }
            buf_u2(b, cp_utf8(cp, n, desc));
            break;
        }
        case '@':
            anno_emit_body(b, v->anno, cp, n);
            break;
        case '[':
            buf_u2(b, (uint16_t)v->item_count);
            for (int i = 0; i < v->item_count; i++)
                anno_emit_value(b, v->items[i], cp, n);
            break;
        default:
            break;
    }
}

static void anno_emit_body(Buffer *b, const IrAnno *a, CpItem *cp, int *n) {
    if (!a) {
        buf_u2(b, cp_utf8(cp, n, "Ljava/lang/Object;"));
        buf_u2(b, 0);
        return;
    }
    buf_u2(b, cp_utf8(cp, n, a->type_desc ? a->type_desc : "Ljava/lang/Object;"));
    int pairs = 0;
    for (int i = 0; i < a->elem_count; i++) {
        if (a->elems[i].name && a->elems[i].value) pairs++;
    }
    buf_u2(b, (uint16_t)pairs);
    for (int i = 0; i < a->elem_count; i++) {
        if (!a->elems[i].name || !a->elems[i].value) continue;
        buf_u2(b, cp_utf8(cp, n, a->elems[i].name));
        anno_emit_value(b, a->elems[i].value, cp, n);
    }
}

static void annpack_add_attr(AnnAttrPack *pk, CpItem *cp, int *n,
                             const char *name, const Buffer *body) {
    uint16_t ni = cp_utf8(cp, n, name);
    buf_u2(&pk->data, ni);
    buf_u4(&pk->data, (uint32_t)body->len);
    buf_bytes(&pk->data, body->data, body->len);
    pk->count++;
}

static void add_signature_attr(AnnAttrPack *pk, const char *sig,
                               CpItem *cp, int *n) {
    if (!sig || !sig[0]) return;
    Buffer body;
    buf_init(&body);
    buf_u2(&body, cp_utf8(cp, n, sig));
    annpack_add_attr(pk, cp, n, "Signature", &body);
    buf_free(&body);
}

static void anno_add_attrs(AnnAttrPack *pk, IrAnno **list, int count,
                           CpItem *cp, int *n) {
    for (int vis = 1; vis >= 0; vis--) {
        int m = 0;
        for (int i = 0; i < count; i++) {
            if (list && list[i] && list[i]->visibility == vis) m++;
        }
        if (m == 0) continue;
        Buffer body;
        buf_init(&body);
        buf_u2(&body, (uint16_t)m);
        for (int i = 0; i < count; i++) {
            if (list && list[i] && list[i]->visibility == vis)
                anno_emit_body(&body, list[i], cp, n);
        }
        annpack_add_attr(pk, cp, n,
                         vis ? "RuntimeVisibleAnnotations"
                             : "RuntimeInvisibleAnnotations",
                         &body);
        buf_free(&body);
    }
}

static void anno_add_param_attrs(AnnAttrPack *pk, const IrMethod *m,
                                 CpItem *cp, int *n) {
    if (!m || m->param_count <= 0) return;
    for (int vis = 1; vis >= 0; vis--) {
        int any = 0;
        for (int k = 0; k < m->param_count; k++) {
            for (int i = 0; i < m->params[k].anno_count; i++) {
                IrAnno *a = m->params[k].annos ? m->params[k].annos[i] : NULL;
                if (a && a->visibility == vis) { any = 1; break; }
            }
            if (any) break;
        }
        if (!any) continue;
        Buffer body;
        buf_init(&body);
        buf_u1(&body, (uint8_t)(m->param_count > 255 ? 255 : m->param_count));
        for (int k = 0; k < m->param_count; k++) {
            int c = 0;
            for (int i = 0; i < m->params[k].anno_count; i++) {
                IrAnno *a = m->params[k].annos ? m->params[k].annos[i] : NULL;
                if (a && a->visibility == vis) c++;
            }
            buf_u2(&body, (uint16_t)c);
            for (int i = 0; i < m->params[k].anno_count; i++) {
                IrAnno *a = m->params[k].annos ? m->params[k].annos[i] : NULL;
                if (a && a->visibility == vis) anno_emit_body(&body, a, cp, n);
            }
        }
        annpack_add_attr(pk, cp, n,
                         vis ? "RuntimeVisibleParameterAnnotations"
                             : "RuntimeInvisibleParameterAnnotations",
                         &body);
        buf_free(&body);
    }
}

static void typeanno_add_attrs(AnnAttrPack *pk, const IrTypeAnno *list,
                               int count, CpItem *cp, int *n) {
    if (!list || count <= 0) return;
    for (int vis = 1; vis >= 0; vis--) {
        int m = 0;
        for (int i = 0; i < count; i++)
            if (list[i].anno && list[i].anno->visibility == vis) m++;
        if (m == 0) continue;
        Buffer body;
        buf_init(&body);
        buf_u2(&body, (uint16_t)m);
        for (int i = 0; i < count; i++) {
            const IrTypeAnno *ta = &list[i];
            if (!ta->anno || ta->anno->visibility != vis) continue;
            buf_u1(&body, (uint8_t)ta->target_type);
            switch (ta->target_type) {
                case 0x16: /* formal_parameter_target */
                    buf_u1(&body, (uint8_t)(ta->target_index & 0xff));
                    break;
                case 0x13: /* field_target */
                case 0x14: /* method_return_target */
                    break;
                default:
                    break;
            }
            int tplen = ta->type_path_len;
            if (tplen < 0) tplen = 0;
            if (tplen > (int)sizeof(ta->type_path)) tplen = (int)sizeof(ta->type_path);
            tplen -= tplen % 2;
            buf_u1(&body, (uint8_t)(tplen / 2));
            for (int pi = 0; pi < tplen; pi += 2) {
                buf_u1(&body, ta->type_path[pi]);     /* type_path_kind */
                buf_u1(&body, ta->type_path[pi + 1]); /* type_argument_index */
            }
            anno_emit_body(&body, ta->anno, cp, n);
        }
        annpack_add_attr(pk, cp, n,
                         vis ? "RuntimeVisibleTypeAnnotations"
                             : "RuntimeInvisibleTypeAnnotations",
                         &body);
        buf_free(&body);
    }
}

int cf_write_program(const IrProgram *p, Buffer *out) {
    CpItem cp[CP_MAX];
    int n = 1;
    memset(cp, 0, sizeof(cp));

    uint16_t this_class = cp_class(cp, &n, p->class_name);
    /* 父类来自 AST 的 extends；没有显式父类时按 JVMS 4.1 用 java/lang/Object
       （接口的 super_class 也必须是 Object，父接口写在 interfaces[] 里） */
    uint16_t super_class = cp_class(cp, &n, p->super_name ? p->super_name
                                                          : "java/lang/Object");
    /* interfaces[] 的 Class 项必须在写常量池之前进池 */
    uint16_t *iface_cp = NULL;
    if (p->iface_count > 0) {
        iface_cp = calloc((size_t)p->iface_count, sizeof(*iface_cp));
        if (!iface_cp) {
            for (int i = 1; i < n; i++) free(cp[i].text);
            return -1;
        }
        for (int i = 0; i < p->iface_count; i++) {
            iface_cp[i] = cp_class(cp, &n, p->ifaces[i]);
            if (!iface_cp[i]) {
                free(iface_cp);
                for (int k = 1; k < n; k++) free(cp[k].text);
                return -1;
            }
        }
    }
    uint16_t code_attr = cp_utf8(cp, &n, "Code");
    uint16_t smt_attr = cp_utf8(cp, &n, "StackMapTable");
    uint16_t exceptions_attr = cp_utf8(cp, &n, "Exceptions");
    uint16_t init_name = cp_utf8(cp, &n, "<init>");
    uint16_t void_desc = cp_utf8(cp, &n, "()V");
    /* 默认构造器要调直接父类的 <init>，不是一律 Object */
    uint16_t init_ref = cp_methodref(cp, &n, p->super_name ? p->super_name
                                                           : "java/lang/Object",
                                     "<init>", "()V");
    /* 类级属性名要在写常量池之前进池 */
    uint16_t bsm_attr = cp_utf8(cp, &n, "BootstrapMethods");

    /* Java 11+ nestmates：嵌套类私有成员访问的一条类属性 */
    uint16_t nest_host_attr = 0, nest_members_attr = 0;
    uint16_t nest_host_idx = 0;
    uint16_t *nest_member_idx = NULL;
    int nest_member_n = 0;
    uint16_t inner_classes_attr = 0;
    typedef struct {
        uint16_t inner;
        uint16_t outer;
        uint16_t inner_name;
        uint16_t flags;
    } InnerClassEntry;
    InnerClassEntry *inner_entries = NULL;
    int inner_count = 0;
    {
        const char *first_dollar = p->class_name ? strchr(p->class_name, '$') : NULL;
        if (first_dollar) {
            char host[512];
            size_t hl = (size_t)(first_dollar - p->class_name);
            if (hl >= sizeof(host)) hl = sizeof(host) - 1;
            memcpy(host, p->class_name, hl);
            host[hl] = 0;
            nest_host_attr = cp_utf8(cp, &n, "NestHost");
            nest_host_idx = cp_class(cp, &n, host);
        } else if (p->class_name) {
            size_t plen = strlen(p->class_name);
            for (int i = 0; i < p->type_decl_count; i++) {
                const char *tn = p->type_decls[i].name;
                if (tn && strlen(tn) > plen + 1 && strncmp(tn, p->class_name, plen) == 0 &&
                    tn[plen] == '$')
                    nest_member_n++;
            }
            if (nest_member_n > 0) {
                nest_members_attr = cp_utf8(cp, &n, "NestMembers");
                nest_member_idx = calloc((size_t)nest_member_n, sizeof(uint16_t));
                int k = 0;
                for (int i = 0; i < p->type_decl_count && k < nest_member_n; i++) {
                    const char *tn = p->type_decls[i].name;
                    if (tn && strlen(tn) > plen + 1 &&
                        strncmp(tn, p->class_name, plen) == 0 && tn[plen] == '$')
                        nest_member_idx[k++] = cp_class(cp, &n, tn);
                }
            }
        }
    }
    /* InnerClasses：javac 会为嵌套类本身以及外层声明的直接成员类写入条目。
       Spring 的 ASM 元数据读取依赖它枚举 @Configuration 成员类。 */
    if (p->class_name) {
        int cap = 4 + p->type_decl_count;
        inner_entries = calloc((size_t)cap, sizeof(InnerClassEntry));
        const char *last_dollar = strrchr(p->class_name, '$');
        if (last_dollar && last_dollar != p->class_name) {
            size_t plen = (size_t)(last_dollar - p->class_name);
            char prefix[512];
            if (plen >= sizeof(prefix)) plen = sizeof(prefix) - 1;
            memcpy(prefix, p->class_name, plen);
            prefix[plen] = 0;
            const char *suffix = last_dollar + 1;
            int anonymous = suffix[0] == 0 || (suffix[0] >= '0' && suffix[0] <= '9') ||
                            suffix[0] == '$' || strstr(suffix, "anon") != NULL;
            InnerClassEntry e;
            e.inner = cp_class(cp, &n, p->class_name);
            e.outer = anonymous ? 0 : cp_class(cp, &n, prefix);
            e.inner_name = anonymous ? 0 : cp_utf8(cp, &n, suffix);
            uint16_t inner_flags = 0;
            if (p->is_public) inner_flags |= ACC_PUBLIC;
            if (p->is_interface) inner_flags |= ACC_INTERFACE | ACC_ABSTRACT;
            else if (p->is_abstract) inner_flags |= ACC_ABSTRACT;
            if (p->is_final || (p->is_enum && !p->is_abstract))
                inner_flags |= ACC_FINAL;
            if (p->is_enum) inner_flags |= ACC_ENUM;
            if (p->is_annotation) inner_flags |= ACC_ANNOTATION;
            if (anonymous) inner_flags = 0;
            else if ((p->is_interface || p->is_enum || p->is_annotation) &&
                     (p->class_name && strchr(p->class_name, '$')))
                inner_flags |= ACC_STATIC;
            e.flags = inner_flags;
            inner_entries[inner_count++] = e;
        }
        size_t plen = strlen(p->class_name);
        for (int i = 0; i < p->type_decl_count; i++) {
            const char *tn = p->type_decls[i].name;
            if (!tn || strlen(tn) <= plen + 1 ||
                strncmp(tn, p->class_name, plen) != 0 || tn[plen] != '$')
                continue;
            const char *suffix = tn + plen + 1;
            if (suffix[0] == 0 || suffix[0] == '$' ||
                (suffix[0] >= '0' && suffix[0] <= '9') || strchr(suffix, '$'))
                continue;
            InnerClassEntry e;
            e.inner = cp_class(cp, &n, tn);
            e.outer = cp_class(cp, &n, p->class_name);
            e.inner_name = cp_utf8(cp, &n, suffix);
            uint16_t inner_flags = 0;
            IrTypeDecl *td = &p->type_decls[i];
            if (td->is_public) inner_flags |= ACC_PUBLIC;
            if (td->is_interface) inner_flags |= ACC_INTERFACE | ACC_ABSTRACT;
            else if (td->is_abstract) inner_flags |= ACC_ABSTRACT;
            if (td->is_final || (td->is_enum && !td->is_abstract))
                inner_flags |= ACC_FINAL;
            if (td->is_enum) inner_flags |= ACC_ENUM;
            if (td->is_annotation) inner_flags |= ACC_ANNOTATION;
            if (td->is_interface || td->is_enum || td->is_annotation ||
                td->is_static_nested)
                inner_flags |= ACC_STATIC;
            e.flags = inner_flags;
            inner_entries[inner_count++] = e;
        }
        if (inner_count > 0)
            inner_classes_attr = cp_utf8(cp, &n, "InnerClasses");
    }

    int count = p->method_count;
    uint16_t enclosing_attr = 0, enclosing_class_idx = 0, enclosing_nat_idx = 0;
    if (p->enclosing_class && p->enclosing_method) {
        enclosing_attr = cp_utf8(cp, &n, "EnclosingMethod");
        enclosing_class_idx = cp_class(cp, &n, p->enclosing_class);
        uint16_t em_name = cp_utf8(cp, &n, p->enclosing_method);
        uint16_t em_desc = cp_utf8(cp, &n,
                                   p->enclosing_desc ? p->enclosing_desc : "()V");
        enclosing_nat_idx = cp_nat(cp, &n, p->enclosing_method,
                                   p->enclosing_desc ? p->enclosing_desc : "()V");
        (void)em_name;
        (void)em_desc;
    }
    uint16_t *mname = calloc((size_t)count + 1, sizeof(*mname));
    uint16_t *mdesc = calloc((size_t)count + 1, sizeof(*mdesc));
    uint16_t *mstack = calloc((size_t)count + 1, sizeof(*mstack));
    uint16_t *mlocals = calloc((size_t)count + 1, sizeof(*mlocals));
    Buffer *codes = calloc((size_t)count + 1, sizeof(*codes));
    uint8_t **smts = calloc((size_t)count + 1, sizeof(*smts));
    uint32_t *smt_lens = calloc((size_t)count + 1, sizeof(*smt_lens));
    CgExceptionEntry **method_exc = calloc((size_t)count + 1, sizeof(*method_exc));
    uint16_t *method_exc_n = calloc((size_t)count + 1, sizeof(*method_exc_n));
    uint16_t **mthrows_cp = calloc((size_t)count + 1, sizeof(*mthrows_cp));
    uint16_t *mthrows_n = calloc((size_t)count + 1, sizeof(*mthrows_n));
    if (!mname || !mdesc || !mstack || !mlocals || !codes || !smts || !smt_lens ||
        !method_exc || !method_exc_n || !mthrows_cp || !mthrows_n) {
        free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
        free(smts); free(smt_lens); free(method_exc); free(method_exc_n);
        free(mthrows_cp); free(mthrows_n);
        for (int i = 1; i < n; i++) free(cp[i].text);
        return -1;
    }
    for (int i = 0; i < count; i++) buf_init(&codes[i]);

    CgCtx cctx;
    cctx.cp = cp;
    cctx.n = &n;
    cctx.class_name = p->class_name;
    cctx.field_ref = 0;
    cctx.field_err_ref = 0;
    cctx.boots = NULL;
    cctx.boot_count = 0;
    cctx.boot_cap = 0;

    cg_reset_error();
    cg_set_source(p->src_name);

    CgEnv env;
    env.opaque = &cctx;
    env.program = p;
    env.push_int = push_int_cb;
    env.push_long = push_long_cb;
    env.push_float = push_float_cb;
    env.push_double = push_double_cb;
    env.push_string = push_string_cb;
    env.push_class = push_class_cb;
    env.getstatic_out = getstatic_out_cb;
    env.invoke_println = invoke_println_cb;
    env.invoke_static = invoke_static_cb;
    env.new_array = new_array_cb;
    env.getstatic_field = getstatic_field_cb;
    env.putstatic_field = putstatic_field_cb;
    env.new_object = new_object_cb;
    env.invokespecial = invokespecial_cb;
    env.invoke_virtual = invokevirtual_cb;
    env.invoke_interface = invoke_interface_cb;
    env.getfield = getfield_cb;
    env.putfield = putfield_cb;
    env.invoke_dynamic_concat = invoke_dynamic_concat_cb;
    env.invoke_dynamic_lambda = invoke_dynamic_lambda_cb;
    env.checkcast = checkcast_cb;
    env.instanceof_cls = instanceof_cb;
    env.class_cp_index = class_cp_index_cb;

    for (int i = 0; i < p->method_count; i++) {
        const IrMethod *m = &p->methods[i];
        /* 描述符由 Lower 按 AST 类型算好（可能引用本类以外的类） */
        const char *desc = m->desc;
        if (!desc) {
            cg_error_at(m->line, m->col, "missing method descriptor");
            break;
        }
        mname[i] = cp_utf8(cp, &n, m->name);
        mdesc[i] = cp_utf8(cp, &n, desc);
        if (m->throws_count > 0) {
            mthrows_cp[i] = calloc((size_t)m->throws_count, sizeof(uint16_t));
            if (!mthrows_cp[i]) {
                cg_error_at(m->line, m->col, "out of memory");
                break;
            }
            mthrows_n[i] = (uint16_t)m->throws_count;
            for (int j = 0; j < m->throws_count; j++) {
                if (m->throws_names[j])
                    mthrows_cp[i][j] = cp_class(cp, &n, m->throws_names[j]);
            }
        }

        /* 抽象方法 / native 方法都没有 Code 属性：不生成字节码，也不建 StackMapTable */
        if (m->is_abstract || m->is_native) {
            mstack[i] = 0;
            mlocals[i] = 0;
            continue;
        }

        cg_exc_reset();
        cg_emit_stmts(m, &codes[i], &env);
        {
            int exc_n = 0;
            const CgExceptionEntry *exc = cg_exc_entries(&exc_n);
            method_exc_n[i] = (uint16_t)exc_n;
            if (exc_n > 0) {
                method_exc[i] = malloc((size_t)exc_n * sizeof(CgExceptionEntry));
                if (!method_exc[i]) {
                    cg_error_at(m->line, m->col, "out of memory");
                    break;
                }
                memcpy(method_exc[i], exc, (size_t)exc_n * sizeof(CgExceptionEntry));
            }
        }
        int stack = cg_stmts_stack(m->stmts, m->stmt_count);
        /* missing return 已由 sema returns 趟拒绝 */
        if (m->return_type == TY_VOID &&
            !cg_stmts_always_return(m->stmts, m->stmt_count)) {
            /* 仅在方法体存在可正常落到末尾的路径时补 return；若所有路径都
               已 return/throw，不生成不可达字节码，避免额外 StackMap 帧要求。 */
            buf_u1(&codes[i], 0xb1);
        }
        if (m->name && strcmp(m->name, "<init>") == 0) {
            int loc = m->locals.max_count > m->locals.count
                          ? m->locals.max_count : m->locals.count;
            if (loc < 1) loc = 1;
            mlocals[i] = (uint16_t)loc;
        } else if (!m->is_static) {
            int loc = m->locals.max_count > m->locals.count
                          ? m->locals.max_count : m->locals.count;
            int need = 1 + m->param_count;
            if (loc < need) loc = need;
            mlocals[i] = (uint16_t)loc;
        } else {
            mlocals[i] = (uint16_t)(m->locals.base +
                                    (m->locals.max_count > m->locals.count
                                         ? m->locals.max_count
                                         : m->locals.count));
        }
        mstack[i] = (uint16_t)stack;
    }

    if (cg_had_error()) {
        for (int i = 0; i < count; i++) buf_free(&codes[i]);
        for (int i = 1; i < n; i++) free(cp[i].text);
        free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
        free(smts); free(smt_lens);
        free_boots(&cctx);
        return -1;
    }

    /* 字节码生成完毕后计算 StackMapTable（可能向常量池追加 Class） */
    ClassLoader *type_loader = p->classpath && p->classpath[0]
        ? class_loader_create(p->classpath) : class_loader_create(NULL);
    SmtCpUser smt_user;
    smt_user.cp = cp;
    smt_user.n = &n;
    smt_user.program = p;
    smt_user.loader = type_loader;
    SmtCp smt_cp;
    smt_cp.userdata = &smt_user;
    smt_cp.get_tag = smt_get_tag;
    smt_cp.get_a = smt_get_a;
    smt_cp.get_b = smt_get_b;
    smt_cp.get_utf8 = smt_get_utf8;
    smt_cp.ensure_class = smt_ensure_class;
    smt_cp.common_reference = smt_common_reference;
    smt_cp.this_class = p->class_name;
    smt_cp.super_class = (p->super_name && p->super_name[0])
                             ? p->super_name
                             : "java/lang/Object";
    smt_cp.is_constructor = 0;

    for (int i = 0; i < p->method_count; i++) {
        const IrMethod *m = &p->methods[i];
        if (m->is_abstract || m->is_native) continue;   /* 没有 Code，也就没有 StackMapTable */
        IrType *entry = NULL;
        const char **entry_cls = NULL;
        int entry_count = 0;
        int has_this = (m->name && strcmp(m->name, "<init>") == 0) || !m->is_static;
        if (has_this) entry_count++;
        for (int k = 0; k < m->param_count; k++) {
            entry_count += ir_type_slots(m->params[k].type);
        }
        if (entry_count > 0) {
            entry = malloc((size_t)entry_count * sizeof(*entry));
            entry_cls = calloc((size_t)entry_count, sizeof(*entry_cls));
            if (!entry || !entry_cls) {
                free(entry);
                free(entry_cls);
                for (int j = 0; j < count; j++) {
                    buf_free(&codes[j]);
                    free(smts[j]);
                }
                for (int j = 1; j < n; j++) free(cp[j].text);
                free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
                free(smts); free(smt_lens);
                type_loader->destroy(type_loader);
                return -1;
            }
            int at = 0;
            if (has_this) {
                entry[at] = TY_OBJECT;
                entry_cls[at] = p->class_name;
                at++;
            }
            for (int k = 0; k < m->param_count; k++) {
                entry[at] = m->params[k].type;
                entry_cls[at] = m->params[k].type_cls;
                at++;
                if (ir_type_slots(m->params[k].type) == 2) {
                    entry[at] = TY_VOID; /* TOP */
                    entry_cls[at] = NULL;
                    at++;
                }
            }
        }
        SmtExcRange exc_buf[64];
        int exc_n = 0;
        smt_cp.is_constructor =
            m->name && strcmp(m->name, "<init>") == 0;
        for (uint16_t e = 0; e < method_exc_n[i] && exc_n < 64; e++) {
            exc_buf[exc_n].start_pc = method_exc[i][e].start_pc;
            exc_buf[exc_n].end_pc = method_exc[i][e].end_pc;
            exc_buf[exc_n].handler_pc = method_exc[i][e].handler_pc;
            exc_buf[exc_n].catch_type = method_exc[i][e].catch_type;
            exc_n++;
        }
        if (getenv("CSGC_DEBUG_SMT_ALL") ||
            (getenv("CSGC_DEBUG_SMT_METHOD") && m->name &&
             strcmp(m->name, getenv("CSGC_DEBUG_SMT_METHOD")) == 0)) {
            fprintf(stderr, "[SMT] method=%s len=%u stack=%d locals=%d entry=%d bytes=",
                    m->name ? m->name : "?", codes[i].len, mstack[i], mlocals[i], entry_count);
            for (uint32_t bi = 0; bi < codes[i].len && bi < 200; bi++)
                fprintf(stderr, "%02x", codes[i].data[bi]);
            fprintf(stderr, "\n");
        }
        if (smt_build(codes[i].data, (uint32_t)codes[i].len,
                      mstack[i], mlocals[i],
                      entry, entry_cls, entry_count, exc_buf, exc_n, &smt_cp,
                      &smts[i], &smt_lens[i]) != 0) {
            fprintf(stderr,
                    "csgc: failed to build StackMapTable for method '%s' in class '%s'\n",
                    m->name ? m->name : "?", p->class_name ? p->class_name : "?");
            free(entry);
            free(entry_cls);
            for (int j = 0; j < count; j++) {
                buf_free(&codes[j]);
                free(smts[j]);
            }
            for (int j = 1; j < n; j++) free(cp[j].text);
            free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
            free(smts); free(smt_lens);
            type_loader->destroy(type_loader);
            return -1;
        }
        free(entry);
        free(entry_cls);
    }

    uint16_t *fname = NULL;
    uint16_t *fdesc = NULL;
    if (p->field_count > 0) {
        fname = calloc((size_t)p->field_count, sizeof(*fname));
        fdesc = calloc((size_t)p->field_count, sizeof(*fdesc));
        if (!fname || !fdesc) {
            free(fname); free(fdesc);
            for (int i = 0; i < count; i++) {
                buf_free(&codes[i]);
                free(smts[i]);
            }
            for (int i = 1; i < n; i++) free(cp[i].text);
            free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
            free(smts); free(smt_lens);
            type_loader->destroy(type_loader);
            return -1;
        }
        for (int i = 0; i < p->field_count; i++) {
            fname[i] = cp_utf8(cp, &n, p->fields[i].name);
            fdesc[i] = cp_utf8(cp, &n, p->fields[i].desc
                                          ? p->fields[i].desc
                                          : type_descriptor(p->fields[i].type, p->class_name));
        }
    }

    /* 注解属性预编码：所有注解常量必须在写常量池前入池 */
    AnnAttrPack class_pack;
    annpack_init(&class_pack);
    anno_add_attrs(&class_pack, p->annos, p->anno_count, cp, &n);
    add_signature_attr(&class_pack, p->signature, cp, &n);
    AnnAttrPack *field_packs = NULL;
    if (p->field_count > 0) {
        field_packs = calloc((size_t)p->field_count, sizeof(*field_packs));
        if (field_packs) {
            for (int i = 0; i < p->field_count; i++) {
                annpack_init(&field_packs[i]);
                anno_add_attrs(&field_packs[i], p->fields[i].annos,
                               p->fields[i].anno_count, cp, &n);
                typeanno_add_attrs(&field_packs[i],
                                   p->fields[i].type_annos,
                                   p->fields[i].type_anno_count, cp, &n);
                add_signature_attr(&field_packs[i], p->fields[i].signature,
                                   cp, &n);
                if (p->fields[i].const_str) {
                    Buffer cvbody;
                    buf_init(&cvbody);
                    buf_u2(&cvbody, cp_string(cp, &n, p->fields[i].const_str));
                    annpack_add_attr(&field_packs[i], cp, &n,
                                     "ConstantValue", &cvbody);
                    buf_free(&cvbody);
                }
            }
        }
    }
    AnnAttrPack *method_packs = NULL;
    if (p->method_count > 0) {
        method_packs = calloc((size_t)p->method_count, sizeof(*method_packs));
        if (method_packs) {
            for (int i = 0; i < p->method_count; i++) {
                annpack_init(&method_packs[i]);
                const IrMethod *m = &p->methods[i];
                anno_add_attrs(&method_packs[i], m->annos, m->anno_count,
                               cp, &n);
                anno_add_param_attrs(&method_packs[i], m, cp, &n);
                typeanno_add_attrs(&method_packs[i], m->type_annos,
                                   m->type_anno_count, cp, &n);
                add_signature_attr(&method_packs[i], m->signature, cp, &n);
                if (m->default_value) {
                    Buffer body;
                    buf_init(&body);
                    anno_emit_value(&body, m->default_value, cp, &n);
                    annpack_add_attr(&method_packs[i], cp, &n,
                                     "AnnotationDefault", &body);
                    buf_free(&body);
                }
            }
        }
    }

    /* record 组件与 sealed permits：同样在常量池落盘前准备索引 */
    uint16_t *rec_name_idx = NULL, *rec_desc_idx = NULL;
    AnnAttrPack *rec_comp_packs = NULL;
    uint16_t record_attr = 0;
    if (p->is_record) {
        record_attr = cp_utf8(cp, &n, "Record");
        int rcn = p->record_component_count;
        if (rcn > 0) {
            rec_name_idx = calloc((size_t)rcn, sizeof(uint16_t));
            rec_desc_idx = calloc((size_t)rcn, sizeof(uint16_t));
            rec_comp_packs = calloc((size_t)rcn, sizeof(AnnAttrPack));
            if (rec_name_idx && rec_desc_idx && rec_comp_packs) {
                for (int i = 0; i < rcn; i++) {
                    rec_name_idx[i] = cp_utf8(cp, &n,
                        p->record_components[i].name ? p->record_components[i].name : "");
                    rec_desc_idx[i] = cp_utf8(cp, &n,
                        p->record_components[i].desc ? p->record_components[i].desc : "Ljava/lang/Object;");
                    annpack_init(&rec_comp_packs[i]);
                    anno_add_attrs(&rec_comp_packs[i],
                                   p->record_components[i].annos,
                                   p->record_components[i].anno_count, cp, &n);
                    add_signature_attr(&rec_comp_packs[i],
                                       p->record_components[i].signature, cp, &n);
                }
            }
        }
    }
    uint16_t permitted_attr = 0;
    uint16_t *permit_idx = NULL;
    if (p->permit_count > 0 && p->permit_names) {
        permitted_attr = cp_utf8(cp, &n, "PermittedSubclasses");
        permit_idx = calloc((size_t)p->permit_count, sizeof(uint16_t));
        if (permit_idx) {
            for (int i = 0; i < p->permit_count; i++)
                permit_idx[i] = cp_class(cp, &n,
                    p->permit_names[i] ? p->permit_names[i] : "java/lang/Object");
        }
    }

    /* -parameters：每个有参数的方法附带 MethodParameters 属性 */
    uint8_t **mpdata = NULL;
    uint32_t *mplen = NULL;
    uint16_t mp_attr = 0;
    if (g_emit_parameters) {
        mpdata = calloc((size_t)p->method_count + 1, sizeof(*mpdata));
        mplen = calloc((size_t)p->method_count + 1, sizeof(*mplen));
        mp_attr = cp_utf8(cp, &n, "MethodParameters");
        if (mpdata && mplen) {
            for (int i = 0; i < p->method_count; i++) {
                const IrMethod *m = &p->methods[i];
                if (m->param_count <= 0 || m->param_count > 255) continue;
                Buffer mb;
                buf_init(&mb);
                buf_u1(&mb, (uint8_t)m->param_count);
                for (int k = 0; k < m->param_count; k++) {
                    const char *pn = m->params[k].name ? m->params[k].name : "";
                    uint16_t ni = cp_utf8(cp, &n, pn);
                    buf_u2(&mb, ni);
                    buf_u2(&mb, 0); /* access_flags：final/synthetic/mandated 暂不置位 */
                }
                mpdata[i] = mb.data;
                mplen[i] = (uint32_t)mb.len;
            }
        }
    }

    buf_u4(out, 0xCAFEBABEu);
    buf_u2(out, 0);
    buf_u2(out, (nest_host_attr || nest_members_attr) ? 61 : 52);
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
            case 5: case 6: {
                uint64_t bits = (uint64_t)e->i64;
                buf_u4(out, (uint32_t)(bits >> 32));
                buf_u4(out, (uint32_t)bits);
                i++;
                break;
            }
            case 7: case 8: case 16: case 19: case 20:
                buf_u2(out, e->a);
                break;
            case 15: /* MethodHandle：reference_kind(u1) + reference_index(u2) */
                buf_u1(out, (uint8_t)e->a);
                buf_u2(out, e->b);
                break;
            default:
                buf_u2(out, e->a);
                buf_u2(out, e->b);
                break;
        }
    }

    /* JVMS 4.1：接口必须同时带 ACC_INTERFACE 与 ACC_ABSTRACT，且不置 ACC_SUPER；
       抽象类保留 ACC_SUPER（与 javac 一致） */
    uint16_t class_flags = (uint16_t)(p->is_public ? ACC_PUBLIC : 0);
    if (p->is_final) class_flags |= ACC_FINAL;
    if (p->is_interface) {
        class_flags |= ACC_INTERFACE | ACC_ABSTRACT;
        if (p->is_annotation) class_flags |= ACC_ANNOTATION;
    } else {
        class_flags |= ACC_SUPER;
        if (p->is_abstract) class_flags |= ACC_ABSTRACT;
        if (p->is_enum) class_flags |= ACC_ENUM;
    }
    buf_u2(out, class_flags);
    buf_u2(out, this_class);
    buf_u2(out, super_class);
    buf_u2(out, (uint16_t)p->iface_count);
    for (int i = 0; i < p->iface_count; i++) buf_u2(out, iface_cp[i]);
    free(iface_cp);
    iface_cp = NULL;

    buf_u2(out, (uint16_t)p->field_count);
    for (int i = 0; i < p->field_count; i++) {
        uint16_t facc = access_bits(p->fields[i].access);
        if (p->fields[i].is_static) facc |= ACC_STATIC;
        if (p->fields[i].is_final) facc |= ACC_FINAL;
        if (p->fields[i].is_enum_constant) facc |= ACC_ENUM;
        /* JLS 9.3：接口字段是 public static final（parser 已置 final，这里兜底） */
        if (p->is_interface) facc |= ACC_FINAL;
        buf_u2(out, facc);
        buf_u2(out, fname[i]);
        buf_u2(out, fdesc[i]);
        if (field_packs && field_packs[i].count > 0) {
            buf_u2(out, (uint16_t)field_packs[i].count);
            buf_bytes(out, field_packs[i].data.data, field_packs[i].data.len);
        } else {
            buf_u2(out, 0); /* attributes_count */
        }
    }
    free(fname);
    free(fdesc);

    /* 接口没有构造器（JLS 9.1.5），不补默认 <init> */
    int emit_default_init = !p->is_interface && !ir_has_method(p, "<init>");
    buf_u2(out, (uint16_t)(p->method_count + (emit_default_init ? 1 : 0)));

    if (emit_default_init) {
        uint8_t init_code[5] = {0x2a, 0xb7, (uint8_t)(init_ref >> 8), (uint8_t)init_ref, 0xb1};
        emit_method(out, access_bits(IR_ACCESS_PUBLIC), init_name, void_desc,
                    code_attr, 1, 1,
                    init_code, (uint16_t)sizeof(init_code), NULL, 0,
                    smt_attr, NULL, 0, exceptions_attr, NULL, 0,
                    mp_attr, NULL, 0, NULL, 0, 0);
    }

    for (int i = 0; i < p->method_count; i++) {
        /* <clinit> 只能是 ACC_STATIC；<init> 只能带一个访问位、不能带 ACC_STATIC */
        uint16_t acc = access_bits(p->methods[i].access);
        if (p->methods[i].name && strcmp(p->methods[i].name, "<clinit>") == 0) {
            acc = ACC_STATIC;
        } else if (p->methods[i].name && strcmp(p->methods[i].name, "<init>") == 0) {
            /* 保持 access_bits 的结果 */
        } else if (p->methods[i].is_static) {
            acc |= ACC_STATIC;
        }
        if (p->methods[i].is_synchronized) {
            acc |= ACC_SYNCHRONIZED;
        }
        if (p->methods[i].is_varargs) {
            acc |= ACC_VARARGS;
        }
        if (p->methods[i].is_bridge) {
            acc |= 0x0040u; /* ACC_BRIDGE */
            acc |= 0x1000u; /* ACC_SYNTHETIC */
        }
        if (p->methods[i].is_abstract) {
            /* 抽象方法只写方法头，没有 Code 属性（JVMS 4.6） */
            acc |= ACC_ABSTRACT;
            emit_method_no_code(out, acc, mname[i], mdesc[i], exceptions_attr,
                                mthrows_cp[i], mthrows_n[i],
                                mp_attr, mpdata ? mpdata[i] : NULL,
                                mplen ? mplen[i] : 0,
                                method_packs ? method_packs[i].data.data : NULL,
                                method_packs ? (uint32_t)method_packs[i].data.len : 0,
                                method_packs ? method_packs[i].count : 0);
            continue;
        }
        if (p->methods[i].is_native) {
            /* native 方法同样只有方法头：实现不在 class 文件里（JVMS 4.6、2.6） */
            acc |= ACC_NATIVE;
            emit_method_no_code(out, acc, mname[i], mdesc[i], exceptions_attr,
                                mthrows_cp[i], mthrows_n[i],
                                mp_attr, mpdata ? mpdata[i] : NULL,
                                mplen ? mplen[i] : 0,
                                method_packs ? method_packs[i].data.data : NULL,
                                method_packs ? (uint32_t)method_packs[i].data.len : 0,
                                method_packs ? method_packs[i].count : 0);
            continue;
        }
        emit_method(out, acc, mname[i], mdesc[i], code_attr,
                    mstack[i], mlocals[i], codes[i].data, (uint16_t)codes[i].len,
                    method_exc[i], method_exc_n[i],
                    smt_attr, smts[i], smt_lens[i], exceptions_attr,
                    mthrows_cp[i], mthrows_n[i],
                    mp_attr, mpdata ? mpdata[i] : NULL,
                    mplen ? mplen[i] : 0,
                    method_packs ? method_packs[i].data.data : NULL,
                    method_packs ? (uint32_t)method_packs[i].data.len : 0,
                    method_packs ? method_packs[i].count : 0);
    }

    /* 类属性：BootstrapMethods + nestmates（NestHost / NestMembers） */
    int class_attr_count = (cctx.boot_count > 0 ? 1 : 0) +
                           (nest_host_attr ? 1 : 0) +
                           (nest_members_attr ? 1 : 0) +
                           (inner_classes_attr ? 1 : 0) +
                           (enclosing_attr ? 1 : 0) +
                           (p->is_record ? 1 : 0) +
                           (p->permit_count > 0 && permit_idx ? 1 : 0) +
                           class_pack.count;
    buf_u2(out, (uint16_t)class_attr_count);
    if (cctx.boot_count > 0) {
        uint32_t body = 2;
        for (int i = 0; i < cctx.boot_count; i++) {
            body += 4u + (uint32_t)cctx.boots[i].arg_count * 2u;
        }
        buf_u2(out, bsm_attr);
        buf_u4(out, body);
        buf_u2(out, (uint16_t)cctx.boot_count);
        for (int i = 0; i < cctx.boot_count; i++) {
            buf_u2(out, cctx.boots[i].method_ref);
            buf_u2(out, cctx.boots[i].arg_count);
            for (uint16_t a = 0; a < cctx.boots[i].arg_count; a++) {
                buf_u2(out, cctx.boots[i].args[a]);
            }
        }
    }
    if (nest_host_attr) {
        buf_u2(out, nest_host_attr);
        buf_u4(out, 2);
        buf_u2(out, nest_host_idx);
    }
    if (nest_members_attr) {
        buf_u2(out, nest_members_attr);
        buf_u4(out, (uint32_t)(2 + nest_member_n * 2));
        buf_u2(out, (uint16_t)nest_member_n);
        for (int i = 0; i < nest_member_n; i++) buf_u2(out, nest_member_idx[i]);
    }
    if (inner_classes_attr) {
        buf_u2(out, inner_classes_attr);
        buf_u4(out, (uint32_t)(2 + inner_count * 8));
        buf_u2(out, (uint16_t)inner_count);
        for (int i = 0; i < inner_count; i++) {
            buf_u2(out, inner_entries[i].inner);
            buf_u2(out, inner_entries[i].outer);
            buf_u2(out, inner_entries[i].inner_name);
            buf_u2(out, inner_entries[i].flags);
        }
    }
    if (enclosing_attr) {
        buf_u2(out, enclosing_attr);
        buf_u4(out, 4);
        buf_u2(out, enclosing_class_idx);
        buf_u2(out, enclosing_nat_idx);
    }
    if (p->is_record) {
        int rcn = p->record_component_count;
        uint32_t body = 2;
        for (int i = 0; i < rcn; i++) {
            body += 6;
            if (rec_comp_packs) body += (uint32_t)rec_comp_packs[i].data.len;
        }
        buf_u2(out, record_attr);
        buf_u4(out, body);
        buf_u2(out, (uint16_t)rcn);
        for (int i = 0; i < rcn; i++) {
            buf_u2(out, rec_name_idx ? rec_name_idx[i] : 0);
            buf_u2(out, rec_desc_idx ? rec_desc_idx[i] : 0);
            if (rec_comp_packs && rec_comp_packs[i].count > 0) {
                buf_u2(out, (uint16_t)rec_comp_packs[i].count);
                buf_bytes(out, rec_comp_packs[i].data.data,
                          rec_comp_packs[i].data.len);
            } else {
                buf_u2(out, 0);
            }
        }
    }
    if (p->permit_count > 0 && permit_idx) {
        buf_u2(out, permitted_attr);
        buf_u4(out, 2u + (uint32_t)p->permit_count * 2u);
        buf_u2(out, (uint16_t)p->permit_count);
        for (int i = 0; i < p->permit_count; i++) buf_u2(out, permit_idx[i]);
    }
    if (class_pack.count > 0 && class_pack.data.len > 0)
        buf_bytes(out, class_pack.data.data, class_pack.data.len);
    if (rec_comp_packs) {
        for (int i = 0; i < p->record_component_count; i++)
            annpack_free(&rec_comp_packs[i]);
        free(rec_comp_packs);
    }
    free(rec_name_idx);
    free(rec_desc_idx);
    free(permit_idx);
    free(inner_entries);
    inner_entries = NULL;
    if (field_packs) {
        for (int i = 0; i < p->field_count; i++) annpack_free(&field_packs[i]);
        free(field_packs);
    }
    if (method_packs) {
        for (int i = 0; i < p->method_count; i++) annpack_free(&method_packs[i]);
        free(method_packs);
    }
    annpack_free(&class_pack);
    free(nest_member_idx);
    free_boots(&cctx);
    if (mpdata) {
        for (int i = 0; i < p->method_count; i++) free(mpdata[i]);
        free(mpdata);
    }
    free(mplen);

    for (int i = 0; i < count; i++) {
        buf_free(&codes[i]);
        free(smts[i]);
        free(method_exc[i]);
        free(mthrows_cp[i]);
    }
    free(mname); free(mdesc); free(mstack); free(mlocals); free(codes);
    free(smts); free(smt_lens); free(method_exc); free(method_exc_n);
    free(mthrows_cp); free(mthrows_n);
    for (int i = 1; i < n; i++) free(cp[i].text);
    type_loader->destroy(type_loader);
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
            if (name && strcmp(name, "Signature") == 0) {
                if (alen != 2) return -1;
                m->signature_index = rd_u2(d + p);
            }
            if (name && strcmp(name, "Exceptions") == 0) {
                if (alen < 2) return -1;
                uint16_t tn = rd_u2(d + p);
                if ((size_t)tn * 2 > alen - 2) return -1;
                if (tn > 0) {
                    m->throws_types = calloc(tn, sizeof(uint16_t));
                    if (!m->throws_types) return -1;
                    for (uint16_t ti = 0; ti < tn; ti++) {
                        m->throws_types[ti] = rd_u2(d + p + 2 + (size_t)ti * 2);
                    }
                    m->throws_count = tn;
                }
            }
            if (name && strcmp(name, "MethodParameters") == 0 && alen >= 1) {
                uint16_t pn = d[p];
                if (1u + (size_t)pn * 4u <= alen) {
                    m->mp_name_indices = calloc(pn ? pn : 1, sizeof(uint16_t));
                    m->mp_flags = calloc(pn ? pn : 1, sizeof(uint8_t));
                    if (!m->mp_name_indices || !m->mp_flags) return -1;
                    for (uint16_t pi = 0; pi < pn; pi++) {
                        m->mp_name_indices[pi] = rd_u2(d + p + 1 + (size_t)pi * 4);
                        m->mp_flags[pi] = d[p + 1 + (size_t)pi * 4 + 2];
                    }
                    m->mp_count = pn;
                }
            }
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
                size_t q = 8u + clen;
                if (q + 2 > alen) return -1;
                uint16_t etlen = rd_u2(attr + q);
                q += 2;
                if (q + (size_t)etlen * 8 > alen) return -1;
                if (etlen > 0) {
                    m->exceptions = calloc(etlen, sizeof(ExceptionEntry));
                    if (!m->exceptions) return -1;
                    for (uint16_t ei = 0; ei < etlen; ei++) {
                        m->exceptions[ei].start_pc = rd_u2(attr + q);
                        m->exceptions[ei].end_pc = rd_u2(attr + q + 2);
                        m->exceptions[ei].handler_pc = rd_u2(attr + q + 4);
                        m->exceptions[ei].catch_type = rd_u2(attr + q + 6);
                        q += 8;
                    }
                    m->exception_count = etlen;
                }
                /* Code 的嵌套属性：只保留 StackMapTable 原始字节，VM 惰性解析。 */
                if (q + 2 <= alen) {
                    uint16_t natts = rd_u2(attr + q);
                    q += 2;
                    for (uint16_t na = 0; na < natts; na++) {
                        if (q + 6 > alen) return -1;
                        uint16_t aname = rd_u2(attr + q);
                        uint32_t nlen = rd_u4(attr + q + 2);
                        q += 6;
                        if (nlen > alen - q) return -1;
                        const char *an = cf_utf8(cf, aname);
                        if (an && strcmp(an, "StackMapTable") == 0) {
                            free(m->stackmap);
                            m->stackmap = malloc(nlen ? nlen : 1);
                            if (!m->stackmap) return -1;
                            if (nlen) memcpy(m->stackmap, attr + q, nlen);
                            m->stackmap_len = nlen;
                        }
                        q += nlen;
                    }
                }
            }
            p += alen;
        }
    }
    *pos = p;
    return 0;
}

/* 只关心 BootstrapMethods：invokedynamic 的引导方法表，其余类级属性跳过 */
static int parse_class_attrs(const uint8_t *d, size_t len, size_t *pos, ClassFile *cf) {
    size_t p = *pos;
    if (p + 2 > len) return 0; /* 老产物可能没有 attributes_count，容忍 */
    uint16_t count = rd_u2(d + p);
    p += 2;
    for (uint16_t i = 0; i < count; i++) {
        if (p + 6 > len) return -1;
        uint16_t aname = rd_u2(d + p);
        uint32_t alen = rd_u4(d + p + 2);
        p += 6;
        if (alen > len - p) return -1;
        const char *name = cf_utf8(cf, aname);
        if (name && strcmp(name, "Signature") == 0) {
            if (alen != 2) return -1;
            cf->signature_index = rd_u2(d + p);
        }
        if (name && strcmp(name, "BootstrapMethods") == 0) {
            if (alen < 2) return -1;
            const uint8_t *attr = d + p;
            uint16_t n = rd_u2(attr);
            cf->bootstraps = calloc(n ? n : 1, sizeof(BootstrapMethod));
            if (!cf->bootstraps) return -1;
            size_t q = 2;
            for (uint16_t b = 0; b < n; b++) {
                if (q + 4 > alen) return -1;
                cf->bootstraps[b].method_ref = rd_u2(attr + q);
                uint16_t argc = rd_u2(attr + q + 2);
                q += 4;
                if ((size_t)argc * 2 > alen - q) return -1;
                if (argc > 0) {
                    cf->bootstraps[b].args = malloc((size_t)argc * sizeof(uint16_t));
                    if (!cf->bootstraps[b].args) return -1;
                    for (uint16_t a = 0; a < argc; a++) {
                        cf->bootstraps[b].args[a] = rd_u2(attr + q);
                        q += 2;
                    }
                }
                cf->bootstraps[b].arg_count = argc;
                cf->bootstrap_count = (uint16_t)(b + 1);
            }
        }
        p += alen;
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
                cf->cp[i].u.integer.hi = rd_u2(d + p);
                cf->cp[i].u.integer.lo = rd_u2(d + p + 2);
                p += 4;
                break;
            case 5: case 6:
                if (p + 8 > len) return -1;
                cf->cp[i].u.lval.hi = rd_u4(d + p);
                cf->cp[i].u.lval.lo = rd_u4(d + p + 4);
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
                cf->cp[i].u.handle.ref_kind = d[p];
                cf->cp[i].u.handle.ref_index = rd_u2(d + p + 1);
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
    cf->interfaces_count = rd_u2(d + p + 6);
    p += 8;
    if ((size_t)cf->interfaces_count * 2 > len - p) return -1;
    if (cf->interfaces_count > 0) {
        cf->interfaces = calloc(cf->interfaces_count, sizeof(*cf->interfaces));
        if (!cf->interfaces) return -1;
        for (uint16_t i = 0; i < cf->interfaces_count; i++) {
            cf->interfaces[i] = rd_u2(d + p + (size_t)i * 2);
        }
    }
    p += (size_t)cf->interfaces_count * 2;

    if (p + 2 > len) return -1;
    cf->fields_count = rd_u2(d + p);
    p += 2;
    cf->fields = NULL;
    if (cf->fields_count > 0) {
        cf->fields = calloc(cf->fields_count, sizeof(FieldInfo));
        if (!cf->fields) return -1;
        for (uint16_t i = 0; i < cf->fields_count; i++) {
            if (p + 8 > len) return -1;
            cf->fields[i].access_flags = rd_u2(d + p);
            cf->fields[i].name_index = rd_u2(d + p + 2);
            cf->fields[i].desc_index = rd_u2(d + p + 4);
            cf->fields[i].constantvalue_index = 0;
            uint16_t attrs = rd_u2(d + p + 6);
            p += 8;
            for (uint16_t a = 0; a < attrs; a++) {
                if (p + 6 > len) return -1;
                uint16_t aname = rd_u2(d + p);
                uint32_t alen = rd_u4(d + p + 2);
                p += 6;
                if (alen > len - p) return -1;
                const char *an = cf_utf8(cf, aname);
                if (an && strcmp(an, "ConstantValue") == 0) {
                    if (alen != 2) return -1;
                    cf->fields[i].constantvalue_index = rd_u2(d + p);
                } else if (an && strcmp(an, "Signature") == 0) {
                    if (alen != 2) return -1;
                    cf->fields[i].signature_index = rd_u2(d + p);
                }
                p += alen;
            }
        }
    }
    if (parse_methods(d, len, &p, cf) != 0) return -1;
    if (parse_class_attrs(d, len, &p, cf) != 0) return -1;
    (void)skip_members;
    cf_indexes_build(cf);
    return 0;
}

const char *cf_class_name(const ClassFile *cf) {
    if (!cf || cf->this_class == 0 || cf->this_class >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[cf->this_class];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

const char *cf_ref_class_name(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 9 && e->tag != 10 && e->tag != 11) return NULL;
    uint16_t ci = e->u.ref.class_index;
    if (ci == 0 || ci >= cf->cp_count) return NULL;
    CpEntry *cls = &cf->cp[ci];
    if (cls->tag != 7) return NULL;
    return cf_utf8(cf, cls->u.class_ref.name_index);
}

/* ---------- 方法/字段名字哈希索引（运行时热路径） ----------
   解释器几乎每条 invoke/getfield 都会按名+描述符查找，线性扫描在大类上是
   O(方法数)。cf_read 完成后一次性建开放寻址哈希；key 直接比较常量池 UTF8，
   不复制字符串。idx==UINT32_MAX 为空槽。 */

typedef struct {
    uint32_t hash;
    uint32_t idx;
} CfIdxSlot;

typedef struct {
    uint32_t cap;
    CfIdxSlot slots[1];
} CfIdx;

static uint32_t cf_fnv_str(const char *s) {
    uint32_t h = 2166136261u;
    while (s && *s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

static uint32_t cf_hash_name_desc(const char *n, const char *d) {
    uint32_t h = cf_fnv_str(n);
    if (d) {
        const char *p = d;
        while (*p) { h ^= (uint8_t)*p++; h *= 16777619u; }
    }
    return h;
}

static uint32_t cf_idx_cap_for(uint32_t count) {
    uint32_t cap = 16;
    while (cap < count * 2u + 1u) cap <<= 1;
    return cap;
}

static void cf_method_idx_build(ClassFile *cf) {
    uint32_t n = cf->methods_count;
    uint32_t cap = cf_idx_cap_for(n);
    CfIdx *t = (CfIdx *)calloc(1, sizeof(CfIdx) + (size_t)cap * sizeof(CfIdxSlot));
    if (!t) return;
    t->cap = cap;
    for (uint32_t i = 0; i < cap; i++) t->slots[i].idx = UINT32_MAX;
    uint32_t mask = cap - 1;
    for (uint16_t i = 0; i < n; i++) {
        const char *mn = cf_utf8(cf, cf->methods[i].name_index);
        const char *md = cf_utf8(cf, cf->methods[i].desc_index);
        if (!mn || !md) continue;
        uint32_t h = cf_hash_name_desc(mn, md);
        uint32_t pos = h & mask;
        int duplicate = 0;
        while (t->slots[pos].idx != UINT32_MAX) {
            uint32_t j = t->slots[pos].idx;
            if (t->slots[pos].hash == h) {
                const char *en = cf_utf8(cf, cf->methods[j].name_index);
                const char *ed = cf_utf8(cf, cf->methods[j].desc_index);
                if (en && ed && strcmp(en, mn) == 0 && strcmp(ed, md) == 0) {
                    duplicate = 1; /* 保留首个，与线性扫描一致 */
                    break;
                }
            }
            pos = (pos + 1) & mask;
        }
        if (duplicate) continue;
        t->slots[pos].hash = h;
        t->slots[pos].idx = i;
    }
    cf->meth_idx = t;
}

static void cf_field_idx_build(ClassFile *cf) {
    uint32_t n = cf->fields_count;
    uint32_t cap = cf_idx_cap_for(n);
    CfIdx *t = (CfIdx *)calloc(1, sizeof(CfIdx) + (size_t)cap * sizeof(CfIdxSlot));
    if (!t) return;
    t->cap = cap;
    for (uint32_t i = 0; i < cap; i++) t->slots[i].idx = UINT32_MAX;
    uint32_t mask = cap - 1;
    for (uint16_t i = 0; i < n; i++) {
        const char *fn = cf_utf8(cf, cf->fields[i].name_index);
        if (!fn) continue;
        uint32_t h = cf_fnv_str(fn);
        uint32_t pos = h & mask;
        int duplicate = 0;
        while (t->slots[pos].idx != UINT32_MAX) {
            uint32_t j = t->slots[pos].idx;
            if (t->slots[pos].hash == h) {
                const char *en = cf_utf8(cf, cf->fields[j].name_index);
                if (en && strcmp(en, fn) == 0) { duplicate = 1; break; }
            }
            pos = (pos + 1) & mask;
        }
        if (duplicate) continue; /* 同名字段保留首个（线性 find_field_index 语义） */
        t->slots[pos].hash = h;
        t->slots[pos].idx = i;
    }
    cf->field_idx = t;
}

void cf_indexes_build(ClassFile *cf) {
    if (!cf) return;
    if (!cf->meth_idx && cf->methods_count) cf_method_idx_build(cf);
    if (!cf->field_idx && cf->fields_count) cf_field_idx_build(cf);
}

const MethodInfo *cf_find_method(const ClassFile *cf, const char *name, const char *desc) {
    if (!cf || !name || !desc) return NULL;
    double _pt0 = PROF_T0();
    const MethodInfo *hit = NULL;
    const CfIdx *t = (const CfIdx *)cf->meth_idx;
    if (t) {
        uint32_t mask = t->cap - 1;
        uint32_t h = cf_hash_name_desc(name, desc);
        uint32_t pos = h & mask;
        while (t->slots[pos].idx != UINT32_MAX) {
            uint32_t j = t->slots[pos].idx;
            if (t->slots[pos].hash == h) {
                const MethodInfo *m = &cf->methods[j];
                const char *mn = cf_utf8(cf, m->name_index);
                const char *md = cf_utf8(cf, m->desc_index);
                if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
                    hit = m;
                    break;
                }
            }
            pos = (pos + 1) & mask;
        }
    } else {
        for (uint16_t i = 0; i < cf->methods_count; i++) {
            const MethodInfo *m = &cf->methods[i];
            const char *mn = cf_utf8(cf, m->name_index);
            const char *md = cf_utf8(cf, m->desc_index);
            if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) { hit = m; break; }
        }
    }
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cf_find_method(indexed)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return hit;
}

int cf_find_field_index(const ClassFile *cf, const char *name) {
    if (!cf || !name) return -1;
    const CfIdx *t = (const CfIdx *)cf->field_idx;
    if (t) {
        uint32_t mask = t->cap - 1;
        uint32_t h = cf_fnv_str(name);
        uint32_t pos = h & mask;
        while (t->slots[pos].idx != UINT32_MAX) {
            uint32_t j = t->slots[pos].idx;
            if (t->slots[pos].hash == h) {
                const char *fn = cf_utf8(cf, cf->fields[j].name_index);
                if (fn && strcmp(fn, name) == 0) return (int)j;
            }
            pos = (pos + 1) & mask;
        }
        return -1;
    }
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        const char *fn = cf_utf8(cf, cf->fields[i].name_index);
        if (fn && strcmp(fn, name) == 0) return (int)i;
    }
    return -1;
}

const MethodInfo *cf_find_method_named(const ClassFile *cf, const char *name) {
    if (!cf) return NULL;
    double _pt0 = PROF_T0();
    const MethodInfo *hit = NULL;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const char *mn = cf_utf8(cf, cf->methods[i].name_index);
        if (mn && strcmp(mn, name) == 0) { hit = &cf->methods[i]; break; }
    }
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cf_find_method_named(linear)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return hit;
}

const BootstrapMethod *cf_bootstrap(const ClassFile *cf, uint16_t index) {
    if (!cf || !cf->bootstraps || index >= cf->bootstrap_count) return NULL;
    return &cf->bootstraps[index];
}

int cf_method_handle(const ClassFile *cf, uint16_t index, uint8_t *ref_kind,
                     uint16_t *ref_index) {
    if (!cf || index == 0 || index >= cf->cp_count) return -1;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 15) return -1;
    if (ref_kind) *ref_kind = e->u.handle.ref_kind;
    if (ref_index) *ref_index = e->u.handle.ref_index;
    return 0;
}

/* ---------- 类级注解元数据读取（@Retention / @Repeatable） ----------
   用于语义分析查询外部注解类的保留策略与可重复容器，不构建完整 AstAnno。 */

typedef struct {
    uint8_t tag;
    uint16_t name_index;     /* tag 7: CONSTANT_Class.name_index */
    const uint8_t *bytes;    /* tag 1: UTF8 载荷 */
    uint16_t blen;
} AcpEntry;

static int acp_copy_utf8(const AcpEntry *cp, uint16_t cp_count, uint16_t idx,
                         char *out, size_t cap) {
    if (!cp || !out || cap == 0 || idx == 0 || idx >= cp_count) return 0;
    const AcpEntry *e = &cp[idx];
    if (e->tag != 1 || !e->bytes) return 0;
    uint16_t n = e->blen;
    if (n >= cap) n = (uint16_t)(cap - 1);
    memcpy(out, e->bytes, n);
    out[n] = 0;
    return 1;
}

static void acp_desc_to_dotted(const char *desc, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!desc) return;
    const char *s = desc;
    size_t n = strlen(desc);
    if (n >= 2 && s[0] == 'L' && s[n - 1] == ';') {
        s++;
        n -= 2;
    }
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; i++) {
        out[i] = s[i] == '/' ? '.' : s[i];
    }
    out[n] = 0;
}

static int acp_skip_nested_anno(const uint8_t *d, size_t len, size_t *p,
                                const AcpEntry *cp, uint16_t cp_count, int depth);

static int acp_elem_value(const uint8_t *d, size_t len, size_t *p,
                          const AcpEntry *cp, uint16_t cp_count, int depth,
                          char *enum_out, size_t enum_cap,
                          char *cls_out, size_t cls_cap) {
    if (depth > 16 || *p >= len) return -1;
    uint8_t tag = d[(*p)++];
    switch (tag) {
        case 'B': case 'C': case 'D': case 'F': case 'I': case 'J':
        case 'S': case 'Z': case 's':
            if (*p + 2 > len) return -1;
            *p += 2;
            return 0;
        case 'e': {
            if (*p + 4 > len) return -1;
            uint16_t const_idx = rd_u2(d + *p + 2);
            *p += 4;
            if (enum_out && enum_cap) {
                acp_copy_utf8(cp, cp_count, const_idx, enum_out, enum_cap);
            }
            return 0;
        }
        case 'c': {
            if (*p + 2 > len) return -1;
            uint16_t cls_idx = rd_u2(d + *p);
            *p += 2;
            if (cls_out && cls_cap) {
                char tmp[256];
                tmp[0] = 0;
                if (cls_idx < cp_count && cp[cls_idx].tag == 7) {
                    acp_copy_utf8(cp, cp_count, cp[cls_idx].name_index,
                                  tmp, sizeof(tmp));
                } else {
                    acp_copy_utf8(cp, cp_count, cls_idx, tmp, sizeof(tmp));
                }
                acp_desc_to_dotted(tmp, cls_out, cls_cap);
            }
            return 0;
        }
        case '@':
            return acp_skip_nested_anno(d, len, p, cp, cp_count, depth + 1);
        case '[': {
            if (*p + 2 > len) return -1;
            uint16_t n = rd_u2(d + *p);
            *p += 2;
            for (uint16_t i = 0; i < n; i++) {
                if (acp_elem_value(d, len, p, cp, cp_count, depth + 1,
                                   enum_out, enum_cap, cls_out, cls_cap) != 0)
                    return -1;
            }
            return 0;
        }
        default:
            return -1;
    }
}

static int acp_skip_nested_anno(const uint8_t *d, size_t len, size_t *p,
                                const AcpEntry *cp, uint16_t cp_count, int depth) {
    if (depth > 16 || *p + 4 > len) return -1;
    uint16_t n = rd_u2(d + *p + 2);
    *p += 4;
    for (uint16_t i = 0; i < n; i++) {
        if (*p + 2 > len) return -1;
        *p += 2; /* element_name_index */
        if (acp_elem_value(d, len, p, cp, cp_count, depth + 1,
                           NULL, 0, NULL, 0) != 0)
            return -1;
    }
    return 0;
}

static int acp_parse_annotations(const uint8_t *d, size_t len, size_t start,
                                 uint32_t alen, const AcpEntry *cp,
                                 uint16_t cp_count, CfAnnoMeta *out) {
    if (alen < 2 || start > len || alen > len - start) return -1;
    size_t p = start;
    size_t end = start + alen;
    uint16_t count = rd_u2(d + p);
    p += 2;
    for (uint16_t i = 0; i < count; i++) {
        if (p + 4 > end) return -1;
        uint16_t type_idx = rd_u2(d + p);
        uint16_t pairs = rd_u2(d + p + 2);
        p += 4;
        char tdesc[256], tname[256];
        tdesc[0] = tname[0] = 0;
        acp_copy_utf8(cp, cp_count, type_idx, tdesc, sizeof(tdesc));
        acp_desc_to_dotted(tdesc, tname, sizeof(tname));
        for (uint16_t k = 0; k < pairs; k++) {
            if (p + 2 > end) return -1;
            uint16_t ename_idx = rd_u2(d + p);
            p += 2;
            char ename[128], enumbuf[64], eclsbuf[256];
            ename[0] = enumbuf[0] = eclsbuf[0] = 0;
            acp_copy_utf8(cp, cp_count, ename_idx, ename, sizeof(ename));
            if (acp_elem_value(d, end, &p, cp, cp_count, 0,
                               enumbuf, sizeof(enumbuf),
                               eclsbuf, sizeof(eclsbuf)) != 0)
                return -1;
            if (strcmp(ename, "value") != 0) continue;
            if (strcmp(tname, "java.lang.annotation.Retention") == 0) {
                if (strcmp(enumbuf, "SOURCE") == 0) out->retention = -1;
                else if (strcmp(enumbuf, "CLASS") == 0) out->retention = 0;
                else if (strcmp(enumbuf, "RUNTIME") == 0) out->retention = 1;
            } else if (strcmp(tname, "java.lang.annotation.Repeatable") == 0) {
                if (eclsbuf[0] && strlen(eclsbuf) < sizeof(out->repeatable)) {
                    strcpy(out->repeatable, eclsbuf);
                }
            }
        }
    }
    return 0;
}

static int acp_skip_members(const uint8_t *d, size_t len, size_t *p,
                            uint16_t count) {
    for (uint16_t i = 0; i < count; i++) {
        if (*p + 8 > len) return -1;
        uint16_t attrs = rd_u2(d + *p + 6);
        *p += 8;
        for (uint16_t a = 0; a < attrs; a++) {
            if (*p + 6 > len) return -1;
            uint32_t alen = rd_u4(d + *p + 2);
            *p += 6;
            if (alen > len - *p) return -1;
            *p += alen;
        }
    }
    return 0;
}

int cf_read_annotation_meta(const uint8_t *d, size_t len, CfAnnoMeta *out) {
    if (!d || !out) return -1;
    memset(out, 0, sizeof(*out));
    out->retention = -2;
    out->repeatable[0] = 0;
    if (len < 10 || rd_u4(d) != 0xCAFEBABEu) return -1;
    size_t p = 8;
    uint16_t cp_count = rd_u2(d + p);
    p += 2;
    if (cp_count == 0) return -1;
    AcpEntry *cp = calloc(cp_count, sizeof(*cp));
    if (!cp) return -1;
    int rc = -1;
    for (uint16_t i = 1; i < cp_count; i++) {
        if (p >= len) goto done;
        uint8_t tag = d[p++];
        cp[i].tag = tag;
        switch (tag) {
            case 1: {
                if (p + 2 > len) goto done;
                uint16_t n = rd_u2(d + p);
                p += 2;
                if (n > len - p) goto done;
                cp[i].bytes = d + p;
                cp[i].blen = n;
                p += n;
                break;
            }
            case 7: case 8: case 16: case 19: case 20:
                if (p + 2 > len) goto done;
                cp[i].name_index = rd_u2(d + p);
                p += 2;
                break;
            case 3: case 4: case 9: case 10: case 11: case 12:
            case 17: case 18:
                if (p + 4 > len) goto done;
                p += 4;
                break;
            case 5: case 6:
                if (p + 8 > len) goto done;
                p += 8;
                i++;
                break;
            case 15:
                if (p + 3 > len) goto done;
                p += 3;
                break;
            default:
                goto done;
        }
    }
    if (p + 8 > len) goto done;
    uint16_t interfaces_count = rd_u2(d + p + 6);
    p += 8;
    if ((size_t)interfaces_count * 2 > len - p) goto done;
    p += (size_t)interfaces_count * 2;
    if (p + 2 > len) goto done;
    uint16_t fields_count = rd_u2(d + p);
    p += 2;
    if (acp_skip_members(d, len, &p, fields_count) != 0) goto done;
    if (p + 2 > len) goto done;
    uint16_t methods_count = rd_u2(d + p);
    p += 2;
    if (acp_skip_members(d, len, &p, methods_count) != 0) goto done;
    if (p + 2 > len) goto done;
    uint16_t attrs = rd_u2(d + p);
    p += 2;
    for (uint16_t a = 0; a < attrs; a++) {
        if (p + 6 > len) goto done;
        uint16_t aname = rd_u2(d + p);
        uint32_t alen = rd_u4(d + p + 2);
        p += 6;
        if (alen > len - p) goto done;
        char an[64];
        an[0] = 0;
        acp_copy_utf8(cp, cp_count, aname, an, sizeof(an));
        if (strcmp(an, "RuntimeVisibleAnnotations") == 0 ||
            strcmp(an, "RuntimeInvisibleAnnotations") == 0) {
            if (acp_parse_annotations(d, len, p, alen, cp, cp_count, out) != 0)
                goto done;
        }
        p += alen;
    }
    rc = 0;
done:
    free(cp);
    return rc;
}

void cf_free(ClassFile *cf) {
    if (!cf) return;
    free(cf->interfaces);
    cf->interfaces = NULL;
    cf->interfaces_count = 0;
    free(cf->fields);
    cf->fields = NULL;
    cf->fields_count = 0;
    if (cf->cp) {
        for (uint16_t i = 0; i < cf->cp_count; i++) {
            if (cf->cp[i].tag == 1) free(cf->cp[i].u.utf8.bytes);
        }
        free(cf->cp);
    }
    if (cf->methods) {
        for (uint16_t i = 0; i < cf->methods_count; i++) {
            free(cf->methods[i].code);
            free(cf->methods[i].exceptions);
            free(cf->methods[i].throws_types);
            free(cf->methods[i].mp_name_indices);
            free(cf->methods[i].mp_flags);
            free(cf->methods[i].csit_meta);
            free(cf->methods[i].stackmap);
        }
        free(cf->methods);
    }
    if (cf->bootstraps) {
        for (uint16_t i = 0; i < cf->bootstrap_count; i++) free(cf->bootstraps[i].args);
        free(cf->bootstraps);
    }
    free(cf->meth_idx);
    free(cf->field_idx);
    memset(cf, 0, sizeof(*cf));
}
