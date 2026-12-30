/* 符号/类型层：全局驻留名池 + Symtab（模块 Enter + 外部类懒加载缓存）。
   对标 javac 的 Names/Symbol/Symtab/Enter；详见 include/sym.h 顶部说明。 */

#include "sym.h"

#include "ast.h"
#include "classfile.h"
#include "classpath.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ===================== 驻留名池 ===================== */

typedef struct NameEnt {
    char *text;
    struct NameEnt *next;
} NameEnt;

static NameEnt **g_name_tab;
static int g_name_bits;
static int g_name_count;

static unsigned sym_fnv(const char *s) {
    unsigned h = 2166136261u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

static int name_tab_grow(void) {
    int nbits = g_name_bits + 1;
    NameEnt **tab = calloc((size_t)1 << nbits, sizeof(*tab));
    if (!tab) return -1;
    for (int i = 0; i < (1 << g_name_bits); i++) {
        NameEnt *p = g_name_tab[i];
        while (p) {
            NameEnt *nx = p->next;
            unsigned b = sym_fnv(p->text) & (unsigned)((1 << nbits) - 1);
            p->next = tab[b];
            tab[b] = p;
            p = nx;
        }
    }
    free(g_name_tab);
    g_name_tab = tab;
    g_name_bits = nbits;
    return 0;
}

const char *sym_name(const char *s) {
    if (!s) return NULL;
    if (!g_name_tab) {
        g_name_bits = 10;
        g_name_tab = calloc((size_t)1 << g_name_bits, sizeof(*g_name_tab));
        if (!g_name_tab) return NULL;
    }
    unsigned b = sym_fnv(s) & (unsigned)((1 << g_name_bits) - 1);
    for (NameEnt *p = g_name_tab[b]; p; p = p->next) {
        if (strcmp(p->text, s) == 0) return p->text;
    }
    /* 装填因子达到 1 时扩容（链均长受控） */
    if (g_name_count >= (1 << g_name_bits) && name_tab_grow() == 0)
        b = sym_fnv(s) & (unsigned)((1 << g_name_bits) - 1);
    NameEnt *e = malloc(sizeof(*e));
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    if (!e || !copy) {
        free(e);
        free(copy);
        return NULL;
    }
    memcpy(copy, s, n);
    e->text = copy;
    e->next = g_name_tab[b];
    g_name_tab[b] = e;
    g_name_count++;
    return copy;
}

int sym_name_eq(const char *a, const char *b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    return strcmp(a, b) == 0;
}

static void name_pool_free(void) {
    if (!g_name_tab) return;
    for (int i = 0; i < (1 << g_name_bits); i++) {
        NameEnt *p = g_name_tab[i];
        while (p) {
            NameEnt *nx = p->next;
            free(p->text);
            free(p);
            p = nx;
        }
    }
    free(g_name_tab);
    g_name_tab = NULL;
    g_name_bits = 0;
    g_name_count = 0;
}

/* ===================== Symtab：类符号表 ===================== */

typedef struct {
    const char *name; /* 二进制名（名池驻留） */
    SymClass *cls;
} ClassSlot;

static ClassSlot *g_cls_tab;
static int g_cls_bits;
static int g_cls_count;

/* 模块包前缀集合（Enter 时由类名前缀建立） */
static void *g_pkg_idx;

static ClassSlot *cls_slot(const char *name, int create) {
    if (!name || !name[0]) return NULL;
    if (!g_cls_tab) {
        g_cls_bits = 10;
        g_cls_tab = calloc((size_t)1 << g_cls_bits, sizeof(*g_cls_tab));
        if (!g_cls_tab) return NULL;
    }
    unsigned mask = (unsigned)((1 << g_cls_bits) - 1);
    unsigned b = sym_fnv(name) & mask;
    while (g_cls_tab[b].name) {
        if (strcmp(g_cls_tab[b].name, name) == 0) return &g_cls_tab[b];
        b = (b + 1) & mask;
    }
    if (!create) return NULL;
    /* 先按需扩容再定位空槽：扩容会整体搬移桶数组，晚于此取得的
       槽地址才是稳定可返回的。 */
    if ((size_t)(g_cls_count + 1) * 4 >= ((size_t)1 << g_cls_bits) * 3) {
        int nbits = g_cls_bits + 1;
        ClassSlot *tab = calloc((size_t)1 << nbits, sizeof(*tab));
        if (tab) {
            for (int i = 0; i < (1 << g_cls_bits); i++) {
                if (!g_cls_tab[i].name) continue;
                unsigned nb = sym_fnv(g_cls_tab[i].name) & (unsigned)((1 << nbits) - 1);
                while (tab[nb].name) nb = (nb + 1) & (unsigned)((1 << nbits) - 1);
                tab[nb] = g_cls_tab[i];
            }
            free(g_cls_tab);
            g_cls_tab = tab;
            g_cls_bits = nbits;
            mask = (unsigned)((1 << g_cls_bits) - 1);
        }
    }
    const char *key = sym_name(name);
    if (!key) return NULL;
    b = sym_fnv(name) & mask;
    while (g_cls_tab[b].name) b = (b + 1) & mask;
    g_cls_tab[b].name = key;
    g_cls_count++;
    return &g_cls_tab[b];
}

/* 找到（或惰性建出）name 对应的 SymClass；create=0 时只查已有。 */
static SymClass *cls_get(const char *name, int create) {
    ClassSlot *slot = cls_slot(name, create);
    if (!slot) return NULL;
    if (!slot->cls && create) {
        SymClass *sc = calloc(1, sizeof(*sc));
        if (!sc) return NULL;
        sc->name = slot->name;
        slot->cls = sc;
    }
    return slot->cls;
}

SymClass *symtab_lookup(const char *binary_name) {
    ClassSlot *slot = cls_slot(binary_name, 0);
    /* 只报模块内声明的类；外部条目属于懒加载，不由本查询触发 */
    if (slot && slot->cls && !slot->cls->external) return slot->cls;
    return NULL;
}

void symtab_enter_module(char *const *binary_names, int count,
                         AstClass *const *decls) {
    for (int i = 0; i < count; i++) {
        if (!binary_names[i]) continue;
        SymClass *sc = cls_get(binary_names[i], 1);
        if (!sc) continue;
        sc->external = 0;
        sc->ast = decls ? decls[i] : NULL;
        sc->ast_index = i;
        /* 包前缀入集合："a/b/C" → "a"、"a/b" */
        const char *p = binary_names[i];
        while ((p = strchr(p, '/')) != NULL) {
            char buf[512];
            size_t n = (size_t)(p - binary_names[i]);
            if (n >= sizeof(buf)) break;
            memcpy(buf, binary_names[i], n);
            buf[n] = 0;
            if (!g_pkg_idx) g_pkg_idx = sym_index_new(64);
            if (g_pkg_idx) sym_index_add(g_pkg_idx, sym_name(buf), 0);
            p++;
        }
    }
}

int symtab_module_has_package(const char *pkg) {
    if (!pkg || !g_pkg_idx) return 0;
    return sym_index_get(g_pkg_idx, sym_name(pkg)) >= 0;
}

/* ===================== 外部类懒加载 ===================== */

static void external_load(SymClass *sc, const char *classpath) {
    if (!sc || sc->load_attempted) return;
    sc->load_attempted = 1;
    uint8_t *data = NULL;
    size_t len = 0;
    if (!classpath || cp_read_class(classpath, sc->name, &data, &len) != 0)
        return;
    ClassFile *cf = calloc(1, sizeof(*cf));
    if (!cf) {
        free(data);
        return;
    }
    class_file_init(cf);
    if (cf->read(cf, data, len) != 0) {
        cf->free(cf);
        free(cf);
        free(data);
        return;
    }
    free(data);
    sc->cf = cf;
}

SymClass *symtab_external(const char *binary_name, const char *classpath) {
    if (!binary_name || !binary_name[0]) return NULL;
    SymClass *sc = cls_get(binary_name, 1);
    if (!sc) return NULL;
    sc->external = 1;
    external_load(sc, classpath);
    return sc;
}

const ClassFile *symtab_external_cf(const char *binary_name,
                                    const char *classpath) {
    SymClass *sc = symtab_external(binary_name, classpath);
    return sc ? sc->cf : NULL;
}

int symtab_external_super(const char *name, const char *classpath,
                          char *buf, size_t cap) {
    if (!name || !buf || cap == 0) return -1;
    SymClass *sc = symtab_external(name, classpath);
    if (!sc || !sc->cf || sc->cf->super_class == 0) return -1;
    const char *sup = cf_utf8(sc->cf, sc->cf->cp[sc->cf->super_class].u.class_ref.name_index);
    if (!sup) return -1;
    snprintf(buf, cap, "%s", sup);
    return 0;
}

int symtab_external_is_interface(const char *name, const char *classpath) {
    if (!name) return 0;
    SymClass *sc = symtab_external(name, classpath);
    if (!sc || !sc->cf) return 0;
    return (sc->cf->access_flags & ACC_INTERFACE) ? 1 : 0;
}

/* ===================== 生命周期 ===================== */

void symtab_clear_module(void) {
    if (!g_cls_tab) return;
    for (int i = 0; i < (1 << g_cls_bits); i++) {
        if (g_cls_tab[i].cls && !g_cls_tab[i].cls->external) {
            free(g_cls_tab[i].cls);
            g_cls_tab[i].cls = NULL;
            /* 保留槽位名字：外部类仍可能引用同一名字；空槽由 create 复用 */
        }
    }
    if (g_pkg_idx) {
        sym_index_free(g_pkg_idx);
        g_pkg_idx = NULL;
    }
}

void symtab_reset(void) {
    if (g_cls_tab) {
        for (int i = 0; i < (1 << g_cls_bits); i++) {
            SymClass *sc = g_cls_tab[i].cls;
            if (sc) {
                if (sc->cf) {
                    sc->cf->free(sc->cf);
                    free(sc->cf);
                }
                free(sc);
            }
        }
        free(g_cls_tab);
        g_cls_tab = NULL;
        g_cls_bits = 0;
        g_cls_count = 0;
    }
    if (g_pkg_idx) {
        sym_index_free(g_pkg_idx);
        g_pkg_idx = NULL;
    }
    name_pool_free();
}

/* ===================== 通用 name→int 哈希 ===================== */

typedef struct {
    const char *key;
    int value;
} IdxEnt;

typedef struct {
    IdxEnt *ents;
    int bits;
    int count;
} SymIdx;

static IdxEnt *idx_probe(SymIdx *idx, const char *name, int create) {
    if (!idx || !idx->ents || !name) return NULL;
    unsigned mask = (unsigned)((1 << idx->bits) - 1);
    unsigned b = sym_fnv(name) & mask;
    while (idx->ents[b].key) {
        if (strcmp(idx->ents[b].key, name) == 0) return &idx->ents[b];
        b = (b + 1) & mask;
    }
    if (!create) return NULL;
    /* 先按需扩容再定位空槽，保证返回的槽地址稳定 */
    if ((size_t)(idx->count + 1) * 4 >= ((size_t)1 << idx->bits) * 3) {
        int nbits = idx->bits + 1;
        IdxEnt *ents = calloc((size_t)1 << nbits, sizeof(*ents));
        if (ents) {
            for (int i = 0; i < (1 << idx->bits); i++) {
                if (!idx->ents[i].key) continue;
                unsigned nb = sym_fnv(idx->ents[i].key) & (unsigned)((1 << nbits) - 1);
                while (ents[nb].key) nb = (nb + 1) & (unsigned)((1 << nbits) - 1);
                ents[nb] = idx->ents[i];
            }
            free(idx->ents);
            idx->ents = ents;
            idx->bits = nbits;
            mask = (unsigned)((1 << idx->bits) - 1);
        }
    }
    b = sym_fnv(name) & mask;
    while (idx->ents[b].key) b = (b + 1) & mask;
    idx->ents[b].key = name;
    idx->ents[b].value = -1;
    idx->count++;
    return &idx->ents[b];
}

void *sym_index_new(int expect) {
    SymIdx *idx = calloc(1, sizeof(*idx));
    if (!idx) return NULL;
    idx->bits = 4;
    while ((1 << idx->bits) < expect * 2) idx->bits++;
    idx->ents = calloc((size_t)1 << idx->bits, sizeof(*idx->ents));
    if (!idx->ents) {
        free(idx);
        return NULL;
    }
    return idx;
}

int sym_index_add(void *idx, const char *name, int value) {
    IdxEnt *e = idx_probe((SymIdx *)idx, name, 1);
    if (!e) return -1;
    if (e->value >= 0) return 1; /* 重名保留先入者 */
    e->value = value;
    return 0;
}

int sym_index_get(const void *idx, const char *name) {
    const IdxEnt *e = idx_probe((SymIdx *)idx, name, 0);
    return e ? e->value : -1;
}

void sym_index_free(void *idx) {
    SymIdx *i = (SymIdx *)idx;
    if (!i) return;
    free(i->ents);
    free(i);
}
