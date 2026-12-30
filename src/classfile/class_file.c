#include "class_file.h"
#include "loader.h"
#include "prof.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cf_read_method(ClassFile *cf, const uint8_t *d, size_t len);
static void cf_free_method(ClassFile *cf);
static void cf_indexes_build(ClassFile *cf);
static const char *cf_class_name(const ClassFile *cf);
static const char *cf_ref_class_name(const ClassFile *cf, uint16_t index);
static const MethodInfo *cf_find_method(const ClassFile *cf, const char *name, const char *desc);
static const MethodInfo *cf_find_method_named(const ClassFile *cf, const char *name);
static int cf_find_field_index(const ClassFile *cf, const char *name);
static const BootstrapMethod *cf_bootstrap(const ClassFile *cf, uint16_t index);
static int cf_method_handle(const ClassFile *cf, uint16_t index, uint8_t *ref_kind,
                            uint16_t *ref_index);

static void class_file_bind_methods(ClassFile *cf)
{
    cf->read = cf_read_method;
    cf->free = cf_free_method;
    cf->indexes_build = cf_indexes_build;
    cf->class_name = cf_class_name;
    cf->ref_class_name = cf_ref_class_name;
    cf->find_method = cf_find_method;
    cf->find_method_named = cf_find_method_named;
    cf->find_field_index = cf_find_field_index;
    cf->bootstrap = cf_bootstrap;
    cf->method_handle = cf_method_handle;
}

void class_file_init(ClassFile *cf)
{
    if (!cf)
        return;
    memset(cf, 0, sizeof(*cf));
    class_file_bind_methods(cf);
}

ClassFile *class_file_create(void)
{
    ClassFile *cf = calloc(1, sizeof(*cf));
    if (!cf)
        return NULL;
    class_file_init(cf);
    return cf;
}

void class_file_destroy(ClassFile *cf)
{
    if (!cf)
        return;
    if (cf->free)
        cf->free(cf);
    free(cf);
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

static int cf_read_method(ClassFile *cf, const uint8_t *d, size_t len) {
    class_file_init(cf);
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

static const char *cf_class_name(const ClassFile *cf) {
    if (!cf || cf->this_class == 0 || cf->this_class >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[cf->this_class];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

static const char *cf_ref_class_name(const ClassFile *cf, uint16_t index) {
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

static void cf_indexes_build(ClassFile *cf) {
    if (!cf) return;
    if (!cf->meth_idx && cf->methods_count) cf_method_idx_build(cf);
    if (!cf->field_idx && cf->fields_count) cf_field_idx_build(cf);
}

static const MethodInfo *cf_find_method(const ClassFile *cf, const char *name, const char *desc) {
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

static int cf_find_field_index(const ClassFile *cf, const char *name) {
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

static const MethodInfo *cf_find_method_named(const ClassFile *cf, const char *name) {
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

static const BootstrapMethod *cf_bootstrap(const ClassFile *cf, uint16_t index) {
    if (!cf || !cf->bootstraps || index >= cf->bootstrap_count) return NULL;
    return &cf->bootstraps[index];
}

static int cf_method_handle(const ClassFile *cf, uint16_t index, uint8_t *ref_kind,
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

static void cf_free_method(ClassFile *cf) {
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
    class_file_init(cf);
}
