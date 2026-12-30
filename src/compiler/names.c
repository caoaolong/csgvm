#include "names.h"
#include "classpath.h"
#include "compiler.h"
#include "loader.h"
#include "classfile.h"
#include "sym.h"
#include <stdarg.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *bin;               /* 二进制名：a/b/C */
    const AstImport *decl;   /* 对应 import 声明（诊断定位） */
} SingleImport;

typedef struct {
    char *bin;               /* 包二进制名：a/b */
    const AstImport *decl;
} OndemandImport;

typedef struct {
    AstProgram *prog;
    const char *pkg;       /* 单元包（"a/b"）；"" 表示默认包 */
    const char *cp;        /* 类路径 */
    char boot[512];        /* 引导类根：CSG_BOOTSTRAP，回退 build/rt/bootstrap */
    char **decl;           /* 本单元声明的简单类名 */
    int decl_count;
    SingleImport *singles;
    int single_count;
    OndemandImport *ondemands;
    int ondemand_count;
    int failed;
    const AstClass *cur_cls; /* 当前正在遍历的类，用于继承嵌套成员类型解析 */
    const char *locals[512]; /* 当前词法作用域内可见的局部变量/形参名 */
    int local_count;
} Names;

static int name_is_local(const Names *n, const char *name) {
    if (!n || !name) return 0;
    for (int i = n->local_count - 1; i >= 0; i--)
        if (n->locals[i] && strcmp(n->locals[i], name) == 0) return 1;
    return 0;
}

static void push_local(Names *n, const char *name) {
    if (n && name && n->local_count < (int)(sizeof(n->locals) / sizeof(n->locals[0])))
        n->locals[n->local_count++] = name;
}

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (!p) return NULL;
    memcpy(p, s, n);
    return p;
}

static int has_slash(const char *s) { return s && strchr(s, '/') != NULL; }

/* 用新名字替换 *slot（旧名字归 AST 所有，唯一引用） */
static int replace_name(Names *n, char **slot, char *new_name) {
    (void)n;
    if (!slot || !new_name) return 0;
    if (*slot && strcmp(*slot, new_name) == 0) {
        free(new_name);
        return 0;
    }
    free(*slot);
    *slot = new_name;
    return 0;
}

static char **g_module_classes;
static int g_module_class_count;
static AstClass **g_module_decls;
static int g_module_decl_count;
/* 头部预解析全部完成后的标志：此后模块类名均为二进制名，
   find_local_class_decl 的 O(1) 快路径语义成立。 */
static int g_module_binary;

void names_set_module_classes(char **binary_names, int count) {
    g_module_classes = binary_names;
    g_module_class_count = count;
}

void names_set_module_decls(AstClass **classes, int count) {
    g_module_decls = classes;
    g_module_decl_count = count;
}

void names_set_module_binary_phase(void) {
    g_module_binary = 1;
}

void names_clear_module_classes(void) {
    g_module_classes = NULL;
    g_module_class_count = 0;
    g_module_decls = NULL;
    g_module_decl_count = 0;
    g_module_binary = 0;
    /* 模块条目的 AST 指针随合并失效：同步撤销 Symtab 模块符号。
       外部类缓存与名池保留（sema 阶段继续用）。 */
    symtab_clear_module();
}

/* 模块内是否声明了该类。探测名恒为二进制名（with_pkg 产物），
   Symtab 键也是二进制名 → 与原线性 strcmp 扫描等价。 */
static int module_has_class(const char *binary_name) {
    if (!binary_name) return 0;
    return symtab_lookup(binary_name) != NULL;
}

/* 模块里是否有名为 pkg 的包：Enter 时从每个类名的全部 '/' 前缀建立，
   命中当且仅当存在类名以 "pkg/" 开头 —— 与原 strncmp 扫描条件一致。 */
static int module_has_package(const char *pkg) {
    if (!pkg) return 0;
    return symtab_module_has_package(pkg);
}

static int file_exists(const char *classpath, const char *binary_name) {
    return cp_has_class(classpath, binary_name) ||
           module_has_class(binary_name);
}

static int package_exists(const Names *n, const char *pkg) {
    return cp_has_package(n->boot, pkg) || cp_has_package(n->cp, pkg) ||
           module_has_package(pkg);
}

static int is_declared(const Names *n, const char *name) {
    for (int i = 0; i < n->decl_count; i++) {
        if (strcmp(n->decl[i], name) == 0) return 1;
    }
    return 0;
}

static char *with_pkg(const Names *n, const char *name) {
    if (!n->pkg || !n->pkg[0]) return dup_text(name);
    char buf[512];
    snprintf(buf, sizeof(buf), "%s/%s", n->pkg, name);
    return dup_text(buf);
}

static void names_error(const Names *n, int line, int col, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s:%d:%d: error: %s\n",
            n->prog && n->prog->src_name ? n->prog->src_name : "<input>",
            line, col, msg);
}

/* import 的简单名：取点分名的最后一段 */
static const char *import_simple(const AstImport *im) {
    const char *dot = im && im->name ? strrchr(im->name, '.') : NULL;
    if (!im || !im->name) return "";
    return dot ? dot + 1 : im->name;
}

/* 点分名 → 内部二进制名（a.b.C → a/b/C；a.b → a/b） */
static char *dotted_to_binary(const char *s) {
    size_t len = strlen(s);
    char *out = malloc(len + 1);
    if (!out) return NULL;
    if (csg_dotted_to_binary(s, out, len + 1) != 0) {
        free(out);
        return NULL;
    }
    return out;
}

/* 限定类型名可能是 a.b.Outer.Inner；包分隔符保持 '/'，嵌套类分隔符按 JVMS 为 '$'。
   从右向左尝试每一个“包/外层类”边界，命中外部 class 或模块内类即返回。 */
static char *resolve_dotted_class(Names *n, const char *dotted) {
    char *bin = dotted_to_binary(dotted);
    if (!bin) return NULL;
    if (file_exists(n->boot, bin) || file_exists(n->cp, bin)) return bin;

    size_t len = strlen(bin);
    for (size_t i = len; i-- > 0;) {
        if (bin[i] != '/') continue;
        bin[i] = '$';
        if (file_exists(n->boot, bin) || file_exists(n->cp, bin)) return bin;
    }
    free(bin);
    return NULL;
}

static void free_import_tables(Names *n) {
    for (int i = 0; i < n->single_count; i++) free(n->singles[i].bin);
    free(n->singles);
    n->singles = NULL;
    n->single_count = 0;
    for (int i = 0; i < n->ondemand_count; i++) free(n->ondemands[i].bin);
    free(n->ondemands);
    n->ondemands = NULL;
    n->ondemand_count = 0;
}

/* 校验 import 声明并建立单类型导入表 / 按需导入表（JLS 7.5）。 */
static int build_import_tables(Names *n, const AstProgram *program) {
    int count = program->import_count;
    if (count <= 0) return 0;
    n->singles = calloc((size_t)count, sizeof(*n->singles));
    n->ondemands = calloc((size_t)count, sizeof(*n->ondemands));
    if (!n->singles || !n->ondemands) {
        names_error(n, 1, 1, "out of memory");
        n->failed = 1;
        return -1;
    }
    for (int i = 0; i < count; i++) {
        const AstImport *im = &program->imports[i];
        char *bin = dotted_to_binary(im->name ? im->name : "");
        if (!bin) {
            names_error(n, im->line, im->col, "out of memory");
            n->failed = 1;
            return -1;
        }
        if (im->is_static) {
            /* 静态成员导入：先看完整名称是否是嵌套类型；否则要求其宿主类存在。
               成员本身的存在性/调用解析由 sema 处理，这里只做导入存在性校验。 */
            int full_ok = file_exists(n->boot, bin) || file_exists(n->cp, bin);
            if (!full_ok) {
                char *nested = resolve_dotted_class(n, im->name ? im->name : "");
                if (nested) {
                    free(bin);
                    bin = nested;
                    full_ok = 1;
                }
            }
            if (full_ok) {
                /* import static Outer.Inner => 等价于单类型导入 Inner */
                const char *simple_s = import_simple(im);
                int dup = -1;
                for (int k = 0; k < n->single_count; k++) {
                    if (strcmp(import_simple(n->singles[k].decl), simple_s) == 0) {
                        dup = k;
                        break;
                    }
                }
                if (dup >= 0) {
                    free(bin);
                    continue;
                }
                n->singles[n->single_count].bin = bin;
                n->singles[n->single_count].decl = im;
                n->single_count++;
                continue;
            }
            /* 非类型：校验宿主类是否存在（import static Owner.member / Owner.*） */
            const char *nm = im->name ? im->name : "";
            const char *dot = strrchr(nm, '.');
            int owner_ok = 0;
            if (!im->is_wildcard && dot && dot > nm) {
                size_t olen = (size_t)(dot - nm);
                char owner_dotted[512];
                if (olen < sizeof(owner_dotted)) {
                    memcpy(owner_dotted, nm, olen);
                    owner_dotted[olen] = 0;
                    char *ob = dotted_to_binary(owner_dotted);
                    if (ob) {
                        owner_ok = file_exists(n->boot, ob) ||
                                   file_exists(n->cp, ob);
                        if (!owner_ok) {
                            char *onest = resolve_dotted_class(n, owner_dotted);
                            if (onest) {
                                free(ob);
                                ob = onest;
                                owner_ok = 1;
                            }
                        }
                        free(ob);
                    }
                }
            } else if (im->is_wildcard) {
                owner_ok = file_exists(n->boot, bin) || file_exists(n->cp, bin);
            }
            if (!owner_ok) {
                names_error(n, im->line, im->col, "cannot find class %s",
                            im->name ? im->name : "");
                free(bin);
                n->failed = 1;
                return -1;
            }
            free(bin);
            continue; /* 静态成员导入不进入类型导入表 */
        }
        if (im->is_wildcard) {
            if (!package_exists(n, bin)) {
                names_error(n, im->line, im->col, "package %s does not exist",
                            im->name ? im->name : "");
                free(bin);
                n->failed = 1;
                return -1;
            }
            int dup = 0;
            for (int k = 0; k < n->ondemand_count; k++) {
                if (strcmp(n->ondemands[k].bin, bin) == 0) { dup = 1; break; }
            }
            if (dup) {
                free(bin);
                continue;
            }
            n->ondemands[n->ondemand_count].bin = bin;
            n->ondemands[n->ondemand_count].decl = im;
            n->ondemand_count++;
            continue;
        }
        const char *simple = import_simple(im);
        if (!simple[0] || strchr(im->name, '.') == NULL) {
            /* 单类型导入必须是 CanonicalName 形式（至少包名 + 类名） */
            names_error(n, im->line, im->col, "invalid single-type import %s",
                        im->name ? im->name : "");
            free(bin);
            n->failed = 1;
            return -1;
        }
        if (is_declared(n, simple)) {
            names_error(n, im->line, im->col,
                        "%s is already defined in this compilation unit", simple);
            free(bin);
            n->failed = 1;
            return -1;
        }
        if (!file_exists(n->boot, bin) && !file_exists(n->cp, bin)) {
            char *nested = resolve_dotted_class(n, im->name ? im->name : "");
            if (nested) {
                free(bin);
                bin = nested;
            }
        }
        if (!file_exists(n->boot, bin) && !file_exists(n->cp, bin)) {
            names_error(n, im->line, im->col, "cannot find class %s",
                        im->name ? im->name : "");
            free(bin);
            n->failed = 1;
            return -1;
        }
        int dup = -1;
        for (int k = 0; k < n->single_count; k++) {
            if (strcmp(import_simple(n->singles[k].decl), simple) == 0) {
                dup = k;
                break;
            }
        }
        if (dup >= 0) {
            if (strcmp(n->singles[dup].bin, bin) == 0) {
                /* JLS 7.5.1：同一类型的重复单类型导入合法 */
                free(bin);
                continue;
            }
            names_error(n, im->line, im->col,
                        "a type with the same simple name '%s' is already imported",
                        simple);
            free(bin);
            n->failed = 1;
            return -1;
        }
        n->singles[n->single_count].bin = bin;
        n->singles[n->single_count].decl = im;
        n->single_count++;
    }
    return 0;
}

static AstClass *find_class_decl_in(AstClass *classes, int count,
                                    const char *name) {
    if (!classes) return NULL;
    for (int i = 0; i < count; i++) {
        AstClass *c = &classes[i];
        if (!c->name) continue;
        if (strcmp(c->name, name) == 0) return c;
        const char *slash = strrchr(name, '/');
        if (slash && strcmp(c->name, slash + 1) == 0) return c;
    }
    return NULL;
}

static AstClass *find_local_class_decl(Names *n, const char *name) {
    if (!n || !name || !name[0]) return NULL;
    AstClass *hit = NULL;
    if (n->prog)
        hit = find_class_decl_in(n->prog->classes, n->prog->class_count, name);
    if (!hit && g_module_decls) {
        if (g_module_binary) {
            /* O(1) 快路径（仅二进制名阶段）。等价性：模块类名唯一
               （compiler.c 建表时查重），原线性扫描的两种命中——
               精确名（branch1）与探测名的简单段（branch2，strrchr+1）——
               在类名均为二进制名时至多各对应一个 Symtab 条目；原扫描返回
               两者中下标较小者，这里取 ast_index 较小者，逐分支一致。
               键查不到即不存在，与扫完整个表返回 NULL 一致。 */
            SymClass *exact = symtab_lookup(name);
            const char *slash = strrchr(name, '/');
            SymClass *simp = slash ? symtab_lookup(slash + 1) : NULL;
            SymClass *best;
            if (exact && simp)
                best = (exact->ast_index < simp->ast_index) ? exact : simp;
            else
                best = exact ? exact : simp;
            if (best && best->ast && best->ast->name) {
                const char *cn = best->ast->name;
                if (strcmp(cn, name) == 0 ||
                    (slash && strcmp(cn, slash + 1) == 0))
                    return (AstClass *)best->ast;
            }
            return NULL;
        }
        /* 头部解析期（类名混合简单/二进制状态）：保留原线性扫描语义。 */
        for (int i = 0; i < g_module_decl_count; i++) {
            AstClass *c = g_module_decls[i];
            if (!c || !c->name) continue;
            if (strcmp(c->name, name) == 0) return c;
            const char *slash = strrchr(name, '/');
            if (slash && strcmp(c->name, slash + 1) == 0) return c;
        }
    }
    return hit;
}

/* 读取外部类 class 文件的直接父类与接口名（内部二进制形式）。 */
static int names_external_supers(Names *n, const char *owner,
                                 char *super_out, size_t scap,
                                 char ifaces[][256], int *icount, int cap) {
    if (super_out && scap) super_out[0] = 0;
    if (icount) *icount = 0;
    if (!n || !owner || !has_slash(owner)) return 0;
    size_t len = 0;
    uint8_t *bytes = NULL;
    if (cp_read_class(n->boot, owner, &bytes, &len) != 0 || !bytes) {
        free(bytes);
        bytes = NULL;
        if (cp_read_class(n->cp, owner, &bytes, &len) != 0 || !bytes) {
            free(bytes);
            return 0;
        }
    }
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    class_file_init(&cf);
    if (cf.read(&cf, bytes, len) != 0) {
        free(bytes);
        return 0;
    }
    free(bytes);
    if (cf.super_class > 0 && cf.super_class < cf.cp_count) {
        const CpEntry *e = &cf.cp[cf.super_class];
        if (e->tag == 7) {
            const char *sn = cf_utf8(&cf, e->u.class_ref.name_index);
            if (sn && super_out && strlen(sn) < scap) {
                strcpy(super_out, sn);
            }
        }
    }
    for (uint16_t i = 0; icount && i < cf.interfaces_count && *icount < cap; i++) {
        uint16_t idx = cf.interfaces[i];
        if (idx == 0 || idx >= cf.cp_count) continue;
        const CpEntry *e = &cf.cp[idx];
        if (e->tag != 7) continue;
        const char *in = cf_utf8(&cf, e->u.class_ref.name_index);
        if (in && strlen(in) < 256) {
            strcpy(ifaces[(*icount)++], in);
        }
    }
    cf.free(&cf);
    return 1;
}

/* 在 owner 自身或继承链上查找嵌套成员类型 name（返回 owner$name 二进制名）。 */
static char *inherited_member_walk(Names *n, const char *owner, const char *name,
                                   int depth) {
    if (!n || !owner || !owner[0] || !name || !name[0] || depth > 16)
        return NULL;
    char cand[512];
    int clen = snprintf(cand, sizeof(cand), "%s$%s", owner, name);
    if (clen > 0 && (size_t)clen < sizeof(cand)) {
        if (file_exists(n->boot, cand) || file_exists(n->cp, cand) ||
            module_has_class(cand))
            return dup_text(cand);
    }
    AstClass *lc = find_local_class_decl(n, owner);
    if (lc) {
        if (lc->super_name && strcmp(lc->super_name, owner) != 0) {
            char *hit = inherited_member_walk(n, lc->super_name, name, depth + 1);
            if (hit) return hit;
        }
        for (int i = 0; lc->ifaces && i < lc->iface_count; i++) {
            if (!lc->ifaces[i] || strcmp(lc->ifaces[i], owner) == 0) continue;
            char *hit = inherited_member_walk(n, lc->ifaces[i], name, depth + 1);
            if (hit) return hit;
        }
        return NULL;
    }
    if (!has_slash(owner)) return NULL;
    char sup[256];
    char ifaces[32][256];
    int ic = 0;
    if (!names_external_supers(n, owner, sup, sizeof(sup), ifaces, &ic, 32))
        return NULL;
    if (sup[0] && strcmp(sup, owner) != 0) {
        char *hit = inherited_member_walk(n, sup, name, depth + 1);
        if (hit) return hit;
    }
    for (int i = 0; i < ic; i++) {
        if (!ifaces[i][0] || strcmp(ifaces[i], owner) == 0) continue;
        char *hit = inherited_member_walk(n, ifaces[i], name, depth + 1);
        if (hit) return hit;
    }
    return NULL;
}

static char *inherited_for_local_class(Names *n, const AstClass *cl,
                                       const char *name, int depth) {
    if (!cl || depth > 8) return NULL;
    if (cl->super_name) {
        char *hit = inherited_member_walk(n, cl->super_name, name, 0);
        if (hit) return hit;
    }
    for (int i = 0; cl->ifaces && i < cl->iface_count; i++) {
        if (!cl->ifaces[i]) continue;
        char *hit = inherited_member_walk(n, cl->ifaces[i], name, 0);
        if (hit) return hit;
    }
    if (cl->outer_name) {
        AstClass *oc = find_local_class_decl(n, cl->outer_name);
        if (oc) return inherited_for_local_class(n, oc, name, depth + 1);
    }
    return NULL;
}

static char *resolve_inherited_member(Names *n, const char *name) {
    if (!n || !n->cur_cls || !name || !name[0]) return NULL;
    return inherited_for_local_class(n, n->cur_cls, name, 0);
}

/* 简单名 → 二进制名；命中返回新分配的字符串，未命中返回 NULL（保留原名）。
   JLS 6.5.5.1 的教学子集顺序：
   本单元声明 → 单类型导入 → 同包 → 按需导入（含隐式 java.lang）→ 默认包。 */
static char *resolve_simple(Names *n, const char *name) {
    if (n->failed) return NULL;
    if (!name || !name[0]) return NULL;
    if (has_slash(name)) return NULL;         /* 已是二进制名 */
    if (name[0] == '[') return NULL;           /* 数组描述符，另由 resolve_desc 处理 */

    if (is_declared(n, name)) return with_pkg(n, name);

    /* 嵌套/局部类型：优先按当前类及词法外层链解析（JLS 6.5.5.1 成员类型
       遮蔽其他同名类型），找不到再退回编译单元的扁平类表。 */
    if (n->cur_cls && n->cur_cls->name && !strchr(name, '/') &&
        !strchr(name, '$')) {
        const char *full = n->cur_cls->name;
        const char *local = full;
        if (n->pkg && n->pkg[0]) {
            size_t plen = strlen(n->pkg);
            if (strncmp(full, n->pkg, plen) == 0 && full[plen] == '/')
                local = full + plen + 1;
        }
        char own[512];
        const char *seg = strrchr(local, '$');
        seg = seg ? seg + 1 : (strrchr(local, '/') ? strrchr(local, '/') + 1 : local);
        snprintf(own, sizeof(own), "%s", seg);
        if (strcmp(own, name) == 0)
            return strchr(full, '/') ? dup_text(full) : with_pkg(n, full);
        char prefix[512];
        snprintf(prefix, sizeof(prefix), "%s", local);
        for (;;) {
            char cand[600];
            snprintf(cand, sizeof(cand), "%s$%s", prefix, name);
            if (is_declared(n, cand)) return with_pkg(n, cand);
            char *dollar = strrchr(prefix, '$');
            if (!dollar) break;
            *dollar = 0;
        }
    }
    /* 扁平类表的嵌套类兜底放到显式/同包/按需导入之后，
       避免把兄弟嵌套类（如 ServerProperties$Reactive$Session）错误地
       遮蔽同名单类型导入（org.springframework.boot.web.servlet.server.Session）。 */
    /* 1) 单类型导入：直接给出二进制名 */
    for (int i = 0; i < n->single_count; i++) {
        if (strcmp(import_simple(n->singles[i].decl), name) == 0)
            return dup_text(n->singles[i].bin);
    }

    /* 2) 同包（命名包中查找 classpath 上的 <pkg>/Name.class） */
    if (n->pkg && n->pkg[0]) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s/%s", n->pkg, name);
        if (file_exists(n->cp, buf)) return dup_text(buf);
    }

    /* 3) 按需导入 + 隐式 java.lang（两者同属 on-demand 导入，按 JLS 冲突即歧义） */
    char *hit = NULL;
    const AstImport *hit_decl = NULL;
    for (int i = 0; i < n->ondemand_count; i++) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s/%s", n->ondemands[i].bin, name);
        if (!file_exists(n->boot, buf) && !file_exists(n->cp, buf)) continue;
        if (!hit) {
            hit = dup_text(buf);
            hit_decl = n->ondemands[i].decl;
        } else if (strcmp(hit, buf) != 0) {
            names_error(n, hit_decl ? hit_decl->line : 1,
                        hit_decl ? hit_decl->col : 1,
                        "reference to %s is ambiguous", name);
            free(hit);
            n->failed = 1;
            return NULL;
        }
    }
    int explicit_java_lang = 0;
    for (int i = 0; i < n->ondemand_count; i++) {
        if (strcmp(n->ondemands[i].bin, "java/lang") == 0) explicit_java_lang = 1;
    }
    if (!explicit_java_lang) {
        char jl[512];
        snprintf(jl, sizeof(jl), "java/lang/%s", name);
        if (file_exists(n->boot, jl) || file_exists(n->cp, jl)) {
            if (!hit) {
                hit = dup_text(jl);
            } else if (strcmp(hit, jl) != 0) {
                names_error(n, hit_decl ? hit_decl->line : 1,
                            hit_decl ? hit_decl->col : 1,
                            "reference to %s is ambiguous", name);
                free(hit);
                n->failed = 1;
                return NULL;
            }
        }
    }
    if (hit) return hit;

    /* 3.5) 当前类/外层类及其父类、父接口继承的嵌套成员类型 */
    char *inh = resolve_inherited_member(n, name);
    if (inh) return inh;

    /* 3.8) 嵌套/局部类型：在编译单元的扁平类表里按 $ 后缀匹配简单名 */
    if (!strchr(name, '/') && !strchr(name, '$')) {
        char *flat = NULL;
        for (int i = 0; i < n->decl_count; i++) {
            const char *d = n->decl[i];
            if (!d) continue;
            const char *dollar = strrchr(d, '$');
            if (dollar && strcmp(dollar + 1, name) == 0) {
                if (flat && strcmp(flat, d) != 0) { free(flat); return NULL; }
                if (!flat) flat = dup_text(d);
            }
        }
        if (flat) {
            char *bin = with_pkg(n, flat);
            free(flat);
            return bin;
        }
    }

    /* 4) 默认包（兼容未命名的既有用例） */
    if (file_exists(n->cp, name)) return dup_text(name);
    return NULL;
}

/* 数组/引用描述符里的类名（"[LException;" → "[Ljava/lang/Exception;"）。
   描述符可以嵌多层 "[["。 */
static char *resolve_desc(Names *n, const char *s) {
    if (!s || s[0] != '[') return NULL;
    const char *l = NULL;
    for (const char *q = s; *q; q++) {
        if (*q == 'L') { l = q; break; }
        if (*q != '[') return NULL;            /* 基本类型数组，无类名 */
    }
    if (!l) return NULL;
    const char *semi = strchr(l, ';');
    if (!semi || semi[1] != 0) return NULL;
    size_t clen = (size_t)(semi - (l + 1));
    if (clen == 0 || clen >= 256) return NULL;
    char cls[256];
    memcpy(cls, l + 1, clen);
    cls[clen] = 0;
    char *bin = resolve_simple(n, cls);
    if (!bin) return NULL;
    size_t pre = (size_t)(l - s);
    char buf[512];
    if (pre + strlen(bin) + 3 >= sizeof(buf)) {
        free(bin);
        return NULL;
    }
    memcpy(buf, s, pre);
    snprintf(buf + pre, sizeof(buf) - pre, "L%s;", bin);
    free(bin);
    return dup_text(buf);
}

static char *resolve_any(Names *n, const char *name) {
    if (n->failed) return NULL;
    if (!name || !name[0]) return NULL;
    if (name[0] == '[') return resolve_desc(n, name);
    /* 点分全限定名（`java.io.PrintStream`）：直接归一成二进制名再探测。 */
    if (strchr(name, '.')) {
        char buf[512];
        size_t k = 0;
        for (const char *q = name; *q && k + 1 < sizeof(buf); q++) {
            buf[k++] = (*q == '.') ? '/' : *q;
        }
        buf[k] = 0;
        if (file_exists(n->boot, buf) || file_exists(n->cp, buf)) return dup_text(buf);
        char *mixed = resolve_dotted_class(n, name);
        if (mixed) return mixed;
        /* 简单名起头的嵌套限定名（`Binder.Context` / `Map.Entry`）：
           先按当前单元规则解析前缀类型，再接 '$' 嵌套段。 */
        const char *last = strrchr(name, '.');
        if (last && last != name) {
            char head[512];
            size_t hl = (size_t)(last - name);
            if (hl < sizeof(head)) {
                memcpy(head, name, hl);
                head[hl] = 0;
                char *hb = resolve_any(n, head);
                if (hb) {
                    char full[512];
                    snprintf(full, sizeof(full), "%s$%s", hb, last + 1);
                    if (file_exists(n->boot, full) || file_exists(n->cp, full) ||
                        is_declared(n, full)) {
                        free(hb);
                        return dup_text(full);
                    }
                    char *inh = inherited_member_walk(n, hb, last + 1, 0);
                    if (inh) {
                        free(hb);
                        return inh;
                    }
                    free(hb);
                }
            }
        }
        /* 源码嵌套类型在符号表中可能整体使用 '$' 连接限定名。 */
        k = 0;
        for (const char *q = name; *q && k + 1 < sizeof(buf); q++) {
            buf[k++] = (*q == '.') ? '$' : *q;
        }
        buf[k] = 0;
        if (is_declared(n, buf)) return with_pkg(n, buf);
        return NULL;
    }
    return resolve_simple(n, name);
}

static int is_primitive_type_name(const char *name) {
    static const char *const kPrimitives[] = {
        "byte", "short", "char", "int", "long",
        "float", "double", "boolean", "void"
    };
    if (!name) return 0;
    for (size_t i = 0; i < sizeof(kPrimitives) / sizeof(kPrimitives[0]); i++) {
        if (strcmp(name, kPrimitives[i]) == 0) return 1;
    }
    return 0;
}

static void resolve_slot(Names *n, char **slot) {
    if (!slot || !*slot || is_primitive_type_name(*slot)) return;
    char *bin = resolve_any(n, *slot);
    if (bin) replace_name(n, slot, bin);
}

/* cls 字段同时承载「类名」和「数组描述符」，交给 resolve_any 分派。
   注意：AstTypeRef.cls 是「借用」语义——它可能直接指向类声明的名字或词法记号文本，
   所以这里只换成新的二进制名，不释放旧串（旧串归其所有者管理）。 */
static int names_ident_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '$';
}

/* 解析泛型实参文本里的类型名；TypeVar/关键字解析不到时原样保留。 */
static void walk_type_args_text(Names *n, const char **slot) {
    if (!slot || !*slot) return;
    const char *s = *slot;
    size_t cap = strlen(s) * 2 + 32, at = 0;
    char *out = malloc(cap);
    if (!out) return;
    for (size_t i = 0; s[i];) {
        unsigned char c = (unsigned char)s[i];
        if (isalpha(c) || c == '_' || c == '$') {
            size_t st = i;
            while (s[i] && names_ident_char((unsigned char)s[i])) i++;
            /* 允许点分限定名（已由 parser 统一为点分形式） */
            while (s[i] == '.' && isalpha((unsigned char)s[i + 1])) {
                i++;
                while (s[i] && names_ident_char((unsigned char)s[i])) i++;
            }
            size_t len = i - st;
            char tok[512];
            if (len >= sizeof(tok)) len = sizeof(tok) - 1;
            memcpy(tok, s + st, len);
            tok[len] = 0;
            const char *repl = tok;
            if (strcmp(tok, "extends") != 0 && strcmp(tok, "super") != 0 &&
                !is_primitive_type_name(tok)) {
                char *bin = resolve_any(n, tok);
                if (bin) repl = bin;
            }
            size_t rl = strlen(repl);
            if (at + rl + 1 > cap) {
                cap = (at + rl + 1) * 2;
                char *nb = realloc(out, cap);
                if (!nb) { free(out); return; }
                out = nb;
            }
            memcpy(out + at, repl, rl);
            at += rl;
            continue;
        }
        if (at + 2 > cap) {
            cap = (at + 2) * 2;
            char *nb = realloc(out, cap);
            if (!nb) { free(out); return; }
            out = nb;
        }
        out[at++] = s[i++];
    }
    out[at] = 0;
    *slot = out;
}

static void walk_type(Names *n, AstTypeRef *t) {
    if (!t) return;
    if (t->type_args) walk_type_args_text(n, &t->type_args);
    if (!t->cls) return;
    char *bin = resolve_any(n, t->cls);
    if (!bin) return;
    if (strcmp(t->cls, bin) == 0) {
        free(bin);
        return;
    }
    t->cls = bin;
}

static void walk_expr(Names *n, AstExpr *e);
static void walk_block(Names *n, AstBlock *b);
static void walk_stmt(Names *n, AstStmt *s);

static void walk_args(Names *n, AstExpr **args, int count) {
    for (int i = 0; i < count; i++) walk_expr(n, args[i]);
}

/* 把纯名字/字段访问链拼回点分文本（java.util.Locale / Outer.Inner.FIELD）。
   仅用于探测类型限定名，不做语义判断。 */
static char *expr_dotted_text(const AstExpr *e) {
    if (!e) return NULL;
    if (e->kind == AST_EX_NAME && e->u.name.name)
        return dup_text(e->u.name.name);
    if (e->kind == AST_EX_FIELD && e->u.field.name) {
        char *base = expr_dotted_text(e->u.field.object);
        if (!base) return NULL;
        size_t need = strlen(base) + strlen(e->u.field.name) + 2;
        char *buf = malloc(need);
        if (!buf) {
            free(base);
            return NULL;
        }
        snprintf(buf, need, "%s.%s", base, e->u.field.name);
        free(base);
        return buf;
    }
    return NULL;
}

static void walk_expr(Names *n, AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EX_BIN:
            walk_expr(n, e->u.bin.lhs);
            walk_expr(n, e->u.bin.rhs);
            break;
        case AST_EX_CMP:
            walk_expr(n, e->u.cmp.lhs);
            walk_expr(n, e->u.cmp.rhs);
            break;
        case AST_EX_LOGIC:
            walk_expr(n, e->u.logic.lhs);
            walk_expr(n, e->u.logic.rhs);
            break;
        case AST_EX_COND:
            walk_expr(n, e->u.cond.cond);
            walk_expr(n, e->u.cond.then_expr);
            walk_expr(n, e->u.cond.else_expr);
            break;
        case AST_EX_INCDEC:
            walk_expr(n, e->u.incdec.operand);
            break;
        case AST_EX_NEG:
        case AST_EX_BITNOT:
        case AST_EX_NOT:
        case AST_EX_ARRAY_LENGTH:
            walk_expr(n, e->u.operand);
            break;
        case AST_EX_CALL:
            /* owner 是「Type.m()」里的类型限定名；NULL 表示无 */
            if (e->u.call.owner) resolve_slot(n, &e->u.call.owner);
            /* 静态调用限定名（Type.m()）按当前单元的 import 表归一化，
               避免合并模块后 sema 用全局 import 表误选同名类。 */
            if (!e->u.call.owner && e->u.call.receiver &&
                e->u.call.receiver->kind == AST_EX_NAME &&
                e->u.call.receiver->u.name.name) {
                const char *rn = e->u.call.receiver->u.name.name;
                if ((unsigned char)rn[0] >= 'A' && (unsigned char)rn[0] <= 'Z' &&
                    !name_is_local(n, rn)) {
                    char *bin = resolve_any(n, rn);
                    if (bin) replace_name(n, &e->u.call.receiver->u.name.name, bin);
                }
            }
            walk_expr(n, e->u.call.receiver);
            walk_args(n, e->u.call.args, e->u.call.arg_count);
            walk_type(n, &e->u.call.varargs_elem);
            if (e->u.call.type_args)
                walk_type_args_text(n, (const char **)&e->u.call.type_args);
            break;
        case AST_EX_FIELD:
            /* 点分限定类型名（java.util.Locale / java.lang.System / Outer.Inner）：
               整条名字链若命中 classpath 上的类，收缩成二进制类型名节点，
               后续 sema 按 Type.FIELD 处理。FIELD 本身（例如 Locale.ENGLISH）
               不会命中类探测，会继续向下遍历对象。 */
            if (e->u.field.name) {
                char *dotted = expr_dotted_text(e);
                if (dotted) {
                    char *bin = resolve_any(n, dotted);
                    free(dotted);
                    if (bin) {
                        e->kind = AST_EX_NAME;
                        e->u.name.name = bin;
                        e->u.name.is_field = 0;
                        e->u.name.owner = NULL;
                        break;
                    }
                }
            }
            /* Type.FIELD：静态字段访问时 object 其实是个类型名 */
            if (e->u.field.object && e->u.field.object->kind == AST_EX_NAME &&
                e->u.field.object->u.name.name &&
                !name_is_local(n, e->u.field.object->u.name.name)) {
                char *bin = resolve_any(n, e->u.field.object->u.name.name);
                if (bin) replace_name(n, &e->u.field.object->u.name.name, bin);
            } else {
                walk_expr(n, e->u.field.object);
            }
            break;
        case AST_EX_NEW_OBJECT:
            if (e->u.new_object.cls) resolve_slot(n, &e->u.new_object.cls);
            if (e->u.new_object.type_args)
                walk_type_args_text(n, &e->u.new_object.type_args);
            walk_args(n, e->u.new_object.args, e->u.new_object.arg_count);
            break;
        case AST_EX_NEW_ARRAY:
            walk_type(n, &e->u.new_array.elem_type);
            walk_expr(n, e->u.new_array.size);
            walk_expr(n, e->u.new_array.size2);
            walk_expr(n, e->u.new_array.size3);
            /* new T[] { Expr, ... }：初始化器里的限定类型名同样要归一化，
               否则 Type.CONSTANT 会以简单名进入 sema，被误判成局部变量。 */
            walk_expr(n, e->u.new_array.init);
            break;
        case AST_EX_ARRAY_LOAD:
            walk_expr(n, e->u.at.array);
            walk_expr(n, e->u.at.index);
            break;
        case AST_EX_ARRAY_INIT:
            for (int i = 0; i < e->u.array_init.count; i++)
                walk_expr(n, e->u.array_init.items[i]);
            break;
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST:
            walk_expr(n, e->u.typeop.operand);
            if (e->u.typeop.type_name) resolve_slot(n, &e->u.typeop.type_name);
            if (e->u.typeop.type_args)
                walk_type_args_text(n, (const char **)&e->u.typeop.type_args);
            break;
        case AST_EX_CLASS_LIT:
            if (e->u.class_lit.binary_name) {
                char *bn = e->u.class_lit.binary_name;
                size_t len = strlen(bn), dims = 0;
                while (len >= 2 && bn[len - 2] == '[' && bn[len - 1] == ']') {
                    dims++;
                    len -= 2;
                }
                if (dims > 0 && len > 0) {
                    /* Type[].class：仅引用类型需要归一化基础类名；基础类型数组
                       保留如 byte[] 交给 sema 生成 JVM 描述符 [B。 */
                    char *base = malloc(len + 1);
                    if (base) {
                        memcpy(base, bn, len);
                        base[len] = 0;
                        if (!is_primitive_type_name(base)) {
                            char *bin = resolve_any(n, base);
                            if (bin) {
                                size_t need = strlen(bin) + dims * 2 + 1;
                                char *full = malloc(need);
                                if (full) {
                                    strcpy(full, bin);
                                    for (size_t d = 0; d < dims; d++) strcat(full, "[]");
                                    replace_name(n, &e->u.class_lit.binary_name, full);
                                }
                                free(bin);
                            }
                        }
                        free(base);
                    }
                } else {
                    resolve_slot(n, &e->u.class_lit.binary_name);
                }
            }
            break;
        case AST_EX_IFACE_SUPER:
            if (e->u.iface_super) resolve_slot(n, &e->u.iface_super);
            break;
        case AST_EX_LAMBDA:
            for (int i = 0; i < e->u.lambda.param_count; i++) {
                walk_type(n, &e->u.lambda.param_types[i]);
            }
            walk_type(n, &e->u.lambda.iface);
            walk_type(n, &e->u.lambda.ret_type);
            for (int i = 0; i < e->u.lambda.cap_count; i++) {
                walk_type(n, &e->u.lambda.cap_types[i]);
            }
            {
                int mark = n->local_count;
                for (int i = 0; i < e->u.lambda.param_count; i++)
                    if (e->u.lambda.param_names)
                        push_local(n, e->u.lambda.param_names[i]);
                for (int i = 0; i < e->u.lambda.body_count; i++) {
                    walk_stmt(n, &e->u.lambda.body_items[i]);
                }
                n->local_count = mark;
            }
            break;
        case AST_EX_METHOD_REF:
            if (e->u.method_ref.type_name) {
                char *tn = e->u.method_ref.type_name;
                size_t len = strlen(tn), dims = 0;
                while (len >= 2 && tn[len - 2] == '[' && tn[len - 1] == ']') {
                    dims++;
                    len -= 2;
                }
                if (dims > 0 && len > 0) {
                    char *base = malloc(len + 1);
                    if (base) {
                        memcpy(base, tn, len);
                        base[len] = 0;
                        char *bin = resolve_any(n, base);
                        if (bin) {
                            size_t need = strlen(bin) + dims * 2 + 1;
                            char *full = malloc(need);
                            if (full) {
                                strcpy(full, bin);
                                for (size_t d = 0; d < dims; d++) strcat(full, "[]");
                                replace_name(n, &e->u.method_ref.type_name, full);
                            }
                            free(bin);
                        }
                        free(base);
                    }
                } else {
                    /* 小写起头的简单标识符（如局部变量 object）很可能不是类型名：
                       保留原样交给 sema 判断是否为值接收者；Windows 上大小写不敏感
                       的文件查找会把 object 误认成 java/lang/Object。 */
                    const char *tn0 = e->u.method_ref.type_name;
                    int simple_lower = tn0 && tn0[0] &&
                        !(tn0[0] >= 'A' && tn0[0] <= 'Z') &&
                        !strchr(tn0, '.') && !strchr(tn0, '/') &&
                        !strchr(tn0, '[') && !strchr(tn0, '$');
                    if (!simple_lower)
                        resolve_slot(n, &e->u.method_ref.type_name);
                }
            }
            walk_expr(n, e->u.method_ref.receiver);
            walk_type(n, &e->u.method_ref.iface);
            walk_type(n, &e->u.method_ref.sam_ret);
            break;
        case AST_EX_SWITCH:
            /* switch 表达式复用 switch 语句体，case 标签与表达式中的类型名
               必须一起走过名称归一化。 */
            walk_stmt(n, e->u.switch_expr.stmt);
            break;
        case AST_EX_ASSIGN:
            walk_expr(n, e->u.assign.lhs);
            walk_expr(n, e->u.assign.rhs);
            break;
        default:
            break;
    }
}

static void walk_stmt(Names *n, AstStmt *s) {
    if (!s) return;
    walk_type(n, &s->type);
    walk_expr(n, s->expr);
    walk_expr(n, s->index);
    walk_expr(n, s->index2);
    walk_expr(n, s->index3);
    if (s->kind == AST_ST_FIELD_STORE && s->object &&
        s->object->kind == AST_EX_NAME && s->object->u.name.name) {
        /* Type.field = v：object 是类型限定名；实例接收者是变量时 resolve_any
           找不到类型会原样保留。 */
        resolve_slot(n, &s->object->u.name.name);
    } else {
        walk_expr(n, s->object);
    }
    walk_args(n, s->args, s->arg_count);
    walk_block(n, &s->then_block);
    walk_block(n, &s->else_block);
    if (s->for_init) walk_stmt(n, s->for_init);
    walk_expr(n, s->for_cond);
    if (s->for_update) walk_stmt(n, s->for_update);
    walk_block(n, &s->for_body);
    for (int i = 0; i < s->case_count; i++) {
        if (s->cases[i].pat_type)
            resolve_slot(n, &s->cases[i].pat_type);
        for (int k = 0; k < s->cases[i].pat_comp_count; k++) {
            if (s->cases[i].pat_comp_types &&
                s->cases[i].pat_comp_types[k])
                resolve_slot(n, &s->cases[i].pat_comp_types[k]);
        }
        walk_block(n, &s->cases[i].body);
    }
    for (int i = 0; i < s->resource_count; i++) {
        if (!s->resources[i].is_var_ref) walk_type(n, &s->resources[i].type);
        walk_expr(n, s->resources[i].init);
    }
    walk_block(n, &s->try_block);
    for (int i = 0; i < s->catch_count; i++) {
        for (int j = 0; j < s->catches[i].type_count; j++) {
            if (s->catches[i].type_names[j]) {
                resolve_slot(n, &s->catches[i].type_names[j]);
            }
        }
        walk_block(n, &s->catches[i].body);
    }
    if (s->has_finally) walk_block(n, &s->finally_block);
}

static void walk_block(Names *n, AstBlock *b) {
    if (!b) return;
    int mark = n->local_count;
    for (int i = 0; i < b->count; i++) {
        AstStmt *st = &b->items[i];
        walk_stmt(n, st);
        if (st->kind == AST_ST_DECL && st->name) push_local(n, st->name);
    }
    n->local_count = mark;
}

static void walk_anno_list(Names *n, AstAnno **list, int count);

static void walk_anno_value(Names *n, AstAnnoValue *v) {
    if (!v) return;
    if (v->kind == 0 && v->expr) {
        walk_expr(n, v->expr);
    } else if (v->kind == 12 && v->anno) {
        AstAnno **one = &v->anno;
        walk_anno_list(n, one, 1);
    } else if (v->kind == 13) {
        for (int i = 0; i < v->item_count; i++) walk_anno_value(n, v->items[i]);
    }
}

static void walk_anno_list(Names *n, AstAnno **list, int count) {
    for (int i = 0; i < count; i++) {
        AstAnno *a = list ? list[i] : NULL;
        if (!a) continue;
        if (a->type_name) resolve_slot(n, &a->type_name);
        for (int k = 0; k < a->elem_count; k++)
            walk_anno_value(n, a->elems[k].value);
    }
}

/* throws 子句里引用方法类型变量（如 <X extends Throwable> ... throws X）时，
   Exceptions 属性必须写擦除后的上界，而不是字面类型变量名 X。 */
static __attribute__((unused)) void rewrite_throws_type_vars(AstMethod *m) {
    if (!m || !m->type_params || !m->type_params[0] || m->throws_count <= 0) return;
    char vars[32][64];
    char bounds[32][256];
    int vn = 0;
    const char *p = strchr(m->type_params, '<');
    if (!p) return;
    p++;
    while (*p && *p != '>') {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p || *p == '>') break;
        int start = 1;
        char name[64];
        int nl = 0;
        while (*p && (names_ident_char((unsigned char)*p)) && *p != '>') {
            if (nl < 63) name[nl++] = *p;
            p++;
        }
        name[nl] = 0;
        (void)start;
        char bound[256];
        strcpy(bound, "java/lang/Throwable");
        const char *save = p;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "extends", 7) == 0 &&
            !names_ident_char((unsigned char)p[7])) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            int bl = 0;
            while (*p && *p != '&' && *p != ',' && *p != '>' &&
                   *p != ' ' && *p != '\t') {
                if (bl < 255) bound[bl++] = *p;
                p++;
            }
            bound[bl] = 0;
        } else {
            p = save;
        }
        /* 跳过该类型变量余下的边界或当前段 */
        int depth = 0;
        while (*p && *p != '>') {
            if (*p == '<') depth++;
            else if (*p == '>') {
                if (depth == 0) break;
                depth--;
            } else if (*p == ',' && depth == 0) {
                break;
            }
            p++;
        }
        if (nl > 0 && vn < 32) {
            strcpy(vars[vn], name);
            strcpy(bounds[vn], bound);
            vn++;
        }
        if (*p == ',') p++;
    }
    for (int k = 0; k < m->throws_count; k++) {
        if (!m->throws_names[k]) continue;
        for (int i = 0; i < vn; i++) {
            if (strcmp(m->throws_names[k], vars[i]) == 0) {
                char *nb = malloc(strlen(bounds[i]) + 1);
                if (nb) {
                    strcpy(nb, bounds[i]);
                    free(m->throws_names[k]);
                    m->throws_names[k] = nb;
                }
                break;
            }
        }
    }
}

/* 解析类型参数声明里的上界类名（跳过已声明的类型变量名）。 */
static void resolve_type_params_text(Names *n, char **slot) {
    if (!slot || !*slot) return;
    const char *s = *slot;
    char vars[32][64];
    int vn = 0;
    /* 收集 <T, U extends X & Y> 中的 T / U */
    const char *p = strchr(s, '<');
    if (!p) return;
    p++;
    int depth = 0;
    int at_start = 1;
    while (*p && (depth > 0 || *p != '>')) {
        if (*p == '<') { depth++; p++; at_start = 0; continue; }
        if (*p == '>') { depth--; p++; continue; }
        if (depth == 0 && (*p == ',' || *p == ' ' || *p == '\t')) {
            if (*p == ',') at_start = 1;
            p++;
            continue;
        }
        if (depth == 0 && at_start && names_ident_char((unsigned char)*p)) {
            int k = 0;
            while (*p && names_ident_char((unsigned char)*p)) {
                if (vn < 32 && k < 63) vars[vn][k++] = *p;
                p++;
            }
            if (vn < 32 && k > 0) {
                vars[vn][k] = 0;
                vn++;
            }
            at_start = 0;
            continue;
        }
        p++;
    }
    size_t cap = strlen(s) * 2 + 32, at = 0;
    char *out = malloc(cap);
    if (!out) return;
    for (const char *q = s; *q;) {
        unsigned char c = (unsigned char)*q;
        if (isalpha(c) || c == '_' || c == '$') {
            char tok[512];
            size_t tl = 0;
            while (*q && names_ident_char((unsigned char)*q)) {
                if (tl < sizeof(tok) - 1) tok[tl++] = *q;
                q++;
            }
            /* 解析器可能在限定名的点号两侧保留空白：把
               `a . B` 合并成 `a.B`，避免嵌套成员名被截断。 */
            for (;;) {
                const char *d = q;
                while (*d == ' ' || *d == '\t') d++;
                if (*d != '.') break;
                d++;
                while (*d == ' ' || *d == '\t') d++;
                if (!(isalpha((unsigned char)*d) || *d == '_' || *d == '$'))
                    break;
                if (tl < sizeof(tok) - 1) tok[tl++] = '.';
                while (*d && names_ident_char((unsigned char)*d)) {
                    if (tl < sizeof(tok) - 1) tok[tl++] = *d;
                    d++;
                }
                q = d;
            }
            tok[tl] = 0;
            int is_var = 0;
            for (int vi = 0; vi < vn; vi++)
                if (strcmp(vars[vi], tok) == 0) { is_var = 1; break; }
            const char *repl = tok;
            if (!is_var && strcmp(tok, "extends") != 0 && strcmp(tok, "super") != 0) {
                char *bin = resolve_any(n, tok);
                if (bin) repl = bin;
            }
            size_t rl = strlen(repl);
            if (at + rl + 1 > cap) {
                cap = (at + rl + 1) * 2;
                char *nb = realloc(out, cap);
                if (!nb) { free(out); return; }
                out = nb;
            }
            memcpy(out + at, repl, rl);
            at += rl;
            continue;
        }
        if (at + 2 > cap) {
            cap = (at + 2) * 2;
            char *nb = realloc(out, cap);
            if (!nb) { free(out); return; }
            out = nb;
        }
        out[at++] = *q++;
    }
    out[at] = 0;
    *slot = out;
}

static void walk_class(Names *n, AstClass *cl) {
    if (!cl) return;
    const AstClass *prev_cls = n->cur_cls;
    n->cur_cls = NULL;
    if (cl->outer_name) resolve_slot(n, &cl->outer_name);
    n->cur_cls = cl;
    resolve_type_params_text(n, &cl->type_params);
    if (cl->super_name) resolve_slot(n, &cl->super_name);
    if (cl->super_args) {
        const char *ta = cl->super_args;
        walk_type_args_text(n, &ta);
        cl->super_args = (char *)ta;
    }
    for (int i = 0; i < cl->iface_count; i++) {
        if (cl->iface_args && cl->iface_args[i]) {
            const char *ta = cl->iface_args[i];
            walk_type_args_text(n, &ta);
            cl->iface_args[i] = (char *)ta;
        }
        if (cl->ifaces[i]) resolve_slot(n, &cl->ifaces[i]);
    }
    for (int i = 0; i < cl->permit_count; i++) {
        if (cl->permit_names[i]) resolve_slot(n, &cl->permit_names[i]);
    }
    walk_anno_list(n, cl->anno_list, cl->anno_count);
    for (int i = 0; i < cl->record_param_count; i++) {
        walk_type(n, &cl->record_params[i].type);
        walk_anno_list(n, cl->record_params[i].anno_list,
                       cl->record_params[i].anno_count);
    }
    for (int i = 0; i < cl->field_count; i++) {
        walk_type(n, &cl->fields[i].type);
        walk_expr(n, cl->fields[i].init);
        walk_anno_list(n, cl->fields[i].anno_list, cl->fields[i].anno_count);
    }
    for (int i = 0; i < cl->static_block_count; i++)
        walk_block(n, &cl->static_blocks[i].block);
    for (int i = 0; i < cl->instance_block_count; i++)
        walk_block(n, &cl->instance_blocks[i].block);
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        resolve_type_params_text(n, &m->type_params);
        walk_type(n, &m->return_type);
        for (int k = 0; k < m->throws_count; k++) resolve_slot(n, &m->throws_names[k]);
        walk_anno_list(n, m->anno_list, m->anno_count);
        walk_anno_value(n, m->default_value);
        for (int k = 0; k < m->param_count; k++) {
            walk_type(n, &m->params[k].type);
            walk_anno_list(n, m->params[k].anno_list, m->params[k].anno_count);
        }
        {
            int mark = n->local_count;
            for (int k = 0; k < m->param_count; k++)
                push_local(n, m->params[k].name);
            walk_block(n, &m->body);
            n->local_count = mark;
        }
    }
    n->cur_cls = prev_cls;
}

static void walk_class_headers(Names *n, AstClass *cl) {
    if (!cl) return;
    const AstClass *prev_cls = n->cur_cls;
    n->cur_cls = NULL;
    if (cl->outer_name) resolve_slot(n, &cl->outer_name);
    n->cur_cls = cl;
    if (cl->super_name) resolve_slot(n, &cl->super_name);
    for (int i = 0; i < cl->iface_count; i++) {
        if (cl->ifaces[i]) resolve_slot(n, &cl->ifaces[i]);
    }
    n->cur_cls = prev_cls;
}

static int resolve_unit_names_impl(AstProgram *program, const char *classpath,
                                   int headers_only) {
    if (!program) return -1;
    Names n;
    memset(&n, 0, sizeof(n));
    n.prog = program;
    n.pkg = program->pkg ? program->pkg : "";
    n.cp = (classpath && classpath[0]) ? classpath : ".";
    snprintf(n.boot, sizeof(n.boot), "%s", compiler_platform_root());

    if (program->class_count > 0) {
        n.decl = calloc((size_t)program->class_count, sizeof(*n.decl));
        if (!n.decl) return -1;
        /* 存副本：下面会把类声明的名字改写成二进制名，简单名表要保持原样。
           头部预解析可能已经给类名加过包名，这里只取最后一段保持简单名。 */
        for (int i = 0; i < program->class_count; i++) {
            const char *nm = program->classes[i].name;
            const char *sl = nm ? strrchr(nm, '/') : NULL;
            n.decl[i] = dup_text(sl ? sl + 1 : nm);
            if (n.decl[i]) n.decl_count++;
        }
    }

    if (build_import_tables(&n, program) != 0 || n.failed) {
        for (int k = 0; k < n.decl_count; k++) free(n.decl[k]);
        free(n.decl);
        free_import_tables(&n);
        return -1;
    }

    /* 先解析所有引用，最后再改类声明的名字：AstTypeRef.cls 常直接借用
       AstClass.name（parser 里 ast_ty_object(cl->name)），引用没换完就改名字
       会让这些借用变成悬垂指针。 */
    for (int i = 0; i < program->class_count && !n.failed; i++) {
        if (headers_only)
            walk_class_headers(&n, &program->classes[i]);
        else
            walk_class(&n, &program->classes[i]);
    }
    for (int i = 0; i < program->class_count && !n.failed; i++) {
        AstClass *cl = &program->classes[i];
        if (cl->name && !has_slash(cl->name)) {
            char *bin = with_pkg(&n, cl->name);
            if (!bin) {
                for (int k = 0; k < n.decl_count; k++) free(n.decl[k]);
                free(n.decl);
                free_import_tables(&n);
                return -1;
            }
            replace_name(&n, &cl->name, bin);
        }
    }
    for (int i = 0; i < n.decl_count; i++) free(n.decl[i]);
    free(n.decl);
    free_import_tables(&n);
    if (n.failed) return -1;
    if (!headers_only) program->names_resolved = 1;
    return 0;
}

int resolve_unit_names(AstProgram *program, const char *classpath) {
    return resolve_unit_names_impl(program, classpath, 0);
}

int resolve_unit_names_headers(AstProgram *program, const char *classpath) {
    return resolve_unit_names_impl(program, classpath, 1);
}