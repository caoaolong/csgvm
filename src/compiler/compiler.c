#include "compiler.h"
#include "ast.h"
#include "ast_json.h"
#include "class_json.h"
#include "classfile.h"
#include "csg.h"
#include "ir.h"
#include "ir_json.h"
#include "lexer.h"
#include "lombok.h"
#include "lower.h"
#include "parser.h"
#include "sema.h"
#include "names.h"
#include "sym.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#else
#include <dirent.h>
#endif

static char *g_platform_root = NULL;

int compiler_set_platform(const char *spec) {
    free(g_platform_root);
    g_platform_root = NULL;
    if (!spec || !spec[0] || strcmp(spec, "rt") == 0 ||
        strcmp(spec, "none") == 0)
        return 0;
    char buf[1024];
    if (strcmp(spec, "jdk17") == 0) {
        struct stat st;
        /* 也允许 JAVA_HOME 直接指向 jmods 目录 */
        if (stat("rt/java/lang/Object.class", &st) != 0 || !S_ISREG(st.st_mode)) {
            fprintf(stderr, "csgc: --platform jdk17 requires project rt\n");
            return -1;
        }
        snprintf(buf, sizeof(buf), "%s", "rt");
    } else {
        snprintf(buf, sizeof(buf), "%s", spec);
    }
    g_platform_root = malloc(strlen(buf) + 1);
    if (!g_platform_root) return -1;
    strcpy(g_platform_root, buf);
    return 0;
}

const char *compiler_platform_root(void) {
    if (g_platform_root && g_platform_root[0]) return g_platform_root;
    const char *boot = getenv("CSG_BOOTSTRAP");
    if (boot && boot[0]) return boot;
    return "build/rt/bootstrap";
}

char *compiler_build_classpath(const char *user_cp) {
    const char *plat = compiler_platform_root();
    const char *cp = (user_cp && user_cp[0]) ? user_cp : ".";
    size_t need = strlen(plat) + 1 + strlen(cp) + 1;
    char *out = malloc(need);
    if (!out) return NULL;
    snprintf(out, need, "%s;%s", plat, cp);
    return out;
}
#if defined(_WIN32) && !defined(__CYGWIN__)
#include <direct.h>
#define CSG_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define CSG_MKDIR(p) mkdir((p), 0755)
#endif

static void derive_sidecar_path(const char *class_path, const char *suffix,
                                char *buf, size_t cap) {
    if (!class_path || !suffix || cap == 0) return;
    snprintf(buf, cap, "%s", class_path);
    char *dot = strrchr(buf, '.');
    char *slash = strrchr(buf, '/');
    char *bslash = strrchr(buf, '\\');
    const char *sep = NULL;
    if (slash && bslash) sep = slash > bslash ? slash : bslash;
    else sep = slash ? slash : bslash;
    size_t n;
    if (dot && (!sep || dot > sep)) n = (size_t)(dot - buf);
    else n = strlen(buf);
    snprintf(buf + n, cap - n, "%s", suffix);
}

static const char *dir_of(const char *path, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", path);
    char *slash = strrchr(buf, '/');
    char *bslash = strrchr(buf, '\\');
    char *sep = NULL;
    if (slash && bslash) sep = slash > bslash ? slash : bslash;
    else sep = slash ? slash : bslash;
    if (!sep) return ".";
    *sep = 0;
    return buf;
}

static void ensure_parent_dirs(const char *path) {
    if (!path) return;
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *q = buf + 1; *q; q++) {
        if (*q != '/' && *q != '\\') continue;
        char saved = *q;
        *q = 0;
        CSG_MKDIR(buf);
        *q = saved;
    }
}

static int dump_sidecars(const char *class_path, const AstProgram *ast,
                         const IrProgram *program, int dump_ir, int dump_ast,
                         int dump_class) {
    char json_path[512];
    if (dump_ast) {
        derive_sidecar_path(class_path, ".ast.json", json_path, sizeof(json_path));
        char *json = ast_to_json(ast);
        if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
            fprintf(stderr, "csgc: cannot write AST JSON: %s\n", json_path);
            ast_json_free(json);
            return -1;
        }
        printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        ast_json_free(json);
    }
    if (dump_ir) {
        derive_sidecar_path(class_path, ".ir.json", json_path, sizeof(json_path));
        char *json = ir_to_json(program);
        if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
            fprintf(stderr, "csgc: cannot write IR JSON: %s\n", json_path);
            ir_json_free(json);
            return -1;
        }
        printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        ir_json_free(json);
    }
    if (dump_class) {
        /* 反读刚写出的 class 文件再序列化，等于顺带自检一遍写出质量 */
        derive_sidecar_path(class_path, ".class.json", json_path, sizeof(json_path));
        size_t len = 0;
        uint8_t *bytes = read_file(class_path, &len);
        if (!bytes) {
            fprintf(stderr, "csgc: cannot read class for JSON: %s\n", class_path);
            return -1;
        }
        ClassFile cf;
        memset(&cf, 0, sizeof(cf));
        class_file_init(&cf);
        if (cf.read(&cf, bytes, len) != 0) {
            fprintf(stderr, "csgc: cannot parse class for JSON: %s\n", class_path);
            free(bytes);
            return -1;
        }
        char *json = class_to_json(&cf);
        int rc = 0;
        if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
            fprintf(stderr, "csgc: cannot write Class JSON: %s\n", json_path);
            rc = -1;
        } else {
            printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        }
        class_json_free(json);
        cf.free(&cf);
        free(bytes);
        if (rc != 0) return -1;
    }
    return 0;
}

static int parse_source_file(const char *src_path, AstProgram *ast) {
    size_t len = 0;
    uint8_t *text = read_file(src_path, &len);
    if (!text) {
        fprintf(stderr, "csgc: cannot read source file: %s\n", src_path);
        return -1;
    }
    TokenList tokens;
    memset(&tokens, 0, sizeof(tokens));
    int rc = lex_source((const char *)text, src_path, &tokens);
    free(text);
    if (rc != 0) {
        lex_free(&tokens);
        return -1;
    }
    memset(ast, 0, sizeof(*ast));
    rc = parse_program(tokens.items, tokens.count, src_path, ast);
    lex_free(&tokens);
    if (rc != 0) {
        ast_free(ast);
        return -1;
    }
    return 0;
}

int compile_source_parse_only(const char *src_path) {
    AstProgram ast;
    if (parse_source_file(src_path, &ast) != 0) return -1;
    ast_free(&ast);
    return 0;
}

int compile_source_parse_only_ast_json(const char *src_path,
                                       const char *out_path) {
    AstProgram ast;
    if (parse_source_file(src_path, &ast) != 0) return -1;
    char json_path[1024];
    if (out_path) {
        snprintf(json_path, sizeof(json_path), "%s", out_path);
    } else {
        snprintf(json_path, sizeof(json_path), "%s.ast.json", src_path);
    }
    char *json = ast_to_json(&ast);
    int rc = -1;
    if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
        fprintf(stderr, "csgc: cannot write AST JSON: %s\n", json_path);
    } else {
        printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        rc = 0;
    }
    ast_json_free(json);
    ast_free(&ast);
    return rc;
}

typedef struct {
    char **items;
    int count;
    int cap;
} PathList;

static void path_list_add(PathList *l, const char *path) {
    if (l->count >= l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        char **tmp = realloc(l->items, (size_t)nc * sizeof(char *));
        if (!tmp) return;
        l->items = tmp;
        l->cap = nc;
    }
    size_t n = strlen(path) + 1;
    char *p = malloc(n);
    if (!p) return;
    memcpy(p, path, n);
    l->items[l->count++] = p;
}

static int ends_with_java(const char *s) {
    size_t n = strlen(s);
    return n >= 5 && strcmp(s + n - 5, ".java") == 0;
}

static void walk_java_files(const char *dir, PathList *out) {
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return;
#if defined(_WIN32) && !defined(__CYGWIN__)
    char pat[1024];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        char child[1024];
        int n = snprintf(child, sizeof(child), "%s\\%s", dir, fd.cFileName);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat cst;
        if (stat(child, &cst) != 0) continue;
        if (S_ISDIR(cst.st_mode)) walk_java_files(child, out);
        else if (S_ISREG(cst.st_mode) && ends_with_java(child))
            path_list_add(out, child);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char child[1024];
        int n = snprintf(child, sizeof(child), "%s/%s", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat cst;
        if (stat(child, &cst) != 0) continue;
        if (S_ISDIR(cst.st_mode)) walk_java_files(child, out);
        else if (S_ISREG(cst.st_mode) && ends_with_java(child))
            path_list_add(out, child);
    }
    closedir(d);
#endif
}

static int cmp_path_ptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void free_unit_shell(AstProgram *p) {
    if (!p) return;
    free(p->pkg);
    for (int i = 0; i < p->import_count; i++) free(p->imports[i].name);
    free(p->imports);
    free(p->classes); /* 类结构已移动到合并后的 program */
    free(p);
}

int compile_module(const char *src_root, const char *out_dir,
                   const char *classpath, int parse_only, int parameters) {
    if (!src_root) return -1;
    /* 每次编译入口重建符号表：清上一次编译的名池/外部类缓存，
       保证库形态反复调用不泄漏（javac: 每个.Context 一套 Symtab）。 */
    symtab_reset();
    PathList files;
    memset(&files, 0, sizeof(files));
    walk_java_files(src_root, &files);
    if (files.count > 1) qsort(files.items, (size_t)files.count, sizeof(char *), cmp_path_ptr);
    if (files.count == 0) {
        fprintf(stderr, "csgc: no .java files under %s\n", src_root);
        free(files.items);
        return -1;
    }
    cf_set_emit_parameters(parameters);
    if (parse_only) {
        int ok = 0, failed = 0;
        for (int i = 0; i < files.count; i++) {
            if (compile_source_parse_only(files.items[i]) == 0) ok++;
            else failed++;
        }
        printf("csgc: module parse summary: total=%d ok=%d failed=%d\n",
               files.count, ok, failed);
        for (int i = 0; i < files.count; i++) free(files.items[i]);
        free(files.items);
        return failed == 0 ? 0 : -1;
    }
    if (!out_dir || !out_dir[0]) {
        fprintf(stderr, "csgc: --module requires -d <outdir>\n");
        for (int i = 0; i < files.count; i++) free(files.items[i]);
        free(files.items);
        return -1;
    }

    AstProgram **units = calloc((size_t)files.count, sizeof(*units));
    if (!units) {
        for (int i = 0; i < files.count; i++) free(files.items[i]);
        free(files.items);
        return -1;
    }
    int parsed = 0, parse_failed = 0, total_classes = 0;
    for (int i = 0; i < files.count; i++) {
        AstProgram *pr = calloc(1, sizeof(*pr));
        if (!pr) { parse_failed++; continue; }
        if (parse_source_file(files.items[i], pr) != 0) {
            free(pr);
            parse_failed++;
            continue;
        }
        if (lombok_transform_program(pr) != 0) {
            ast_free(pr);
            free(pr);
            parse_failed++;
            continue;
        }
        units[parsed++] = pr;
        total_classes += pr->class_count;
    }
    if (parse_failed > 0) {
        fprintf(stderr, "csgc: module parse failed for %d/%d files\n",
                parse_failed, files.count);
        for (int i = 0; i < parsed; i++) ast_free(units[i]);
        free(units);
        for (int i = 0; i < files.count; i++) free(files.items[i]);
        free(files.items);
        return -1;
    }

    /* 建立模块级源符号索引：同模块类在 import/同包/按需导入解析时可见。 */
    char **mod_names = calloc((size_t)(total_classes ? total_classes : 1),
                              sizeof(char *));
    int mod_count = 0;
    for (int i = 0; i < parsed; i++) {
        AstProgram *pr = units[i];
        for (int c = 0; c < pr->class_count; c++) {
            AstClass *cl = &pr->classes[c];
            size_t need = (pr->pkg ? strlen(pr->pkg) + 1 : 0) +
                          strlen(cl->name) + 1;
            char *bin = malloc(need);
            if (!bin) continue;
            if (pr->pkg && pr->pkg[0])
                snprintf(bin, need, "%s/%s", pr->pkg, cl->name);
            else
                snprintf(bin, need, "%s", cl->name);
            for (int k = 0; k < mod_count; k++) {
                if (strcmp(mod_names[k], bin) == 0) {
                    fprintf(stderr, "csgc: duplicate class in module: %s\n", bin);
                    free(bin);
                    bin = NULL;
                    break;
                }
            }
            if (bin) mod_names[mod_count++] = bin;
        }
    }
    names_set_module_classes(mod_names, mod_count);

    /* 模块内全部 AST 类声明（借用各单元数组，合并前有效）：供继承链遍历
       跨源文件查找父类/父接口及继承的嵌套成员类型。 */
    AstClass **mod_decls = calloc((size_t)(total_classes ? total_classes : 1),
                                  sizeof(*mod_decls));
    int mod_decl_count = 0;
    if (mod_decls) {
        for (int i = 0; i < parsed; i++) {
            for (int c = 0; c < units[i]->class_count; c++)
                mod_decls[mod_decl_count++] = &units[i]->classes[c];
        }
        names_set_module_decls(mod_decls, mod_decl_count);
    }
    /* Enter（javac: comp.Enter）：模块类入全局 Symtab，
       名称解析的 module_has_class / find_local_class_decl 走 O(1) 查找。
       mod_names[i] 与 mod_decls[i] 来自同一遍循环，按下标对齐。 */
    symtab_enter_module(mod_names, mod_count, mod_decls);

    const char *user_cp = (classpath && classpath[0]) ? classpath : ".";
    size_t cp_need = strlen(user_cp) + strlen(out_dir) + 2;
    char *effective_cp = malloc(cp_need);
    if (!effective_cp) {
        names_clear_module_classes();
        for (int i = 0; i < mod_count; i++) free(mod_names[i]);
        free(mod_names);
        free(mod_decls);
        for (int i = 0; i < parsed; i++) ast_free(units[i]);
        free(units);
        for (int i = 0; i < files.count; i++) free(files.items[i]);
        free(files.items);
        return -1;
    }
    snprintf(effective_cp, cp_need, "%s;%s", user_cp, out_dir);

    int rc = 0;
    int progress = getenv("CSGC_PROGRESS") != NULL;
    if (progress)
        fprintf(stderr, "csgc[progress]: parsed %d files, %d classes\n",
                parsed, total_classes);
    /* 头部预解析：先拿到所有模块类的父类/接口二进制名，完整解析阶段才能
       沿模块内继承链查找继承的嵌套类型。 */
    for (int i = 0; i < parsed && rc == 0; i++) {
        if (resolve_unit_names_headers(units[i], effective_cp) != 0) rc = -1;
    }
    /* 此后全部模块类名已改写为二进制名（resolve_unit_names_impl 末尾的
       统一改名），names.c 启用 find_local_class_decl 的 O(1) 快路径。
       headers 失败时解析循环不会执行，标记只是无害地提前设置。 */
    names_set_module_binary_phase();
    for (int i = 0; i < parsed && rc == 0; i++) {
        if (progress && (i % 25 == 0 || i + 1 == parsed)) {
            fprintf(stderr, "csgc[progress]: resolve names %d/%d\n", i, parsed);
            fflush(stderr);
        }
        if (resolve_unit_names(units[i], effective_cp) != 0) rc = -1;
    }
    if (progress) {
        fprintf(stderr, "csgc[progress]: names resolved rc=%d\n", rc);
        fflush(stderr);
    }
    if (rc != 0) {
        names_clear_module_classes();
        for (int i = 0; i < mod_count; i++) free(mod_names[i]);
        free(mod_names);
        free(mod_decls);
        free(effective_cp);
        for (int i = 0; i < parsed; i++) ast_free(units[i]);
        free(units);
        for (int i = 0; i < files.count; i++) free(files.items[i]);
        free(files.items);
        return -1;
    }
    names_clear_module_classes();

    /* 合并全部编译单元到一张 AST 类型表：sema/lower 天然按多文件符号表工作。 */
    AstProgram combined;
    memset(&combined, 0, sizeof(combined));
    combined.src_name = src_root;
    combined.names_resolved = 1; /* 各单元已独立完成名称解析，合并后不再重跑 */
    combined.classes = calloc((size_t)(total_classes ? total_classes : 1),
                              sizeof(AstClass));
    if (!combined.classes) rc = -1;
    if (rc == 0) {
        int total_imports = 0;
        for (int i = 0; i < parsed; i++) total_imports += units[i]->import_count;
        if (total_imports > 0) {
            combined.imports = calloc((size_t)total_imports,
                                      sizeof(*combined.imports));
            if (!combined.imports) rc = -1;
        }
    }
    if (rc == 0) {
        for (int i = 0; i < parsed; i++) {
            AstProgram *pr = units[i];
            for (int k = 0; k < pr->import_count; k++)
                combined.imports[combined.import_count++] = pr->imports[k];
            pr->import_count = 0;
            free(pr->imports);
            pr->imports = NULL;
            for (int c = 0; c < pr->class_count; c++) {
                combined.classes[combined.class_count++] = pr->classes[c];
            }
            pr->class_count = 0;
            free(pr->classes);
            pr->classes = NULL;
            free_unit_shell(pr);
            units[i] = NULL;
        }
        if (progress) {
            fprintf(stderr, "csgc[progress]: sema start (%d classes)\n",
                    combined.class_count);
            fflush(stderr);
        }
        if (sema_analyze(&combined, effective_cp) != 0) rc = -1;
        if (progress) {
            fprintf(stderr, "csgc[progress]: sema done rc=%d\n", rc);
            fflush(stderr);
        }
    }

    if (rc == 0) {
        char *combined_cp = compiler_build_classpath(effective_cp);
        if (!combined_cp) rc = -1;
        else {
            /* 共享类型表：整个模块构建一次（javac Symtab 思路），
               各类 IrProgram 借用；替代过去每类一份的全量深拷贝。 */
            int shared_decl_count = 0;
            IrTypeDecl *shared_decls =
                lower_build_type_table(&combined, &shared_decl_count);
            if (combined.class_count > 0 && !shared_decls) rc = -1;
            if (rc == 0) lower_set_shared_type_table(shared_decls, shared_decl_count);
            for (int ci = 0; ci < combined.class_count && rc == 0; ci++) {
                const AstClass *cl = &combined.classes[ci];
                if (progress && (ci % 25 == 0 || ci + 1 == combined.class_count)) {
                    fprintf(stderr, "csgc[progress]: lower/write %d/%d %s\n",
                            ci, combined.class_count, cl->name ? cl->name : "?");
                    fflush(stderr);
                }
                IrProgram program;
                memset(&program, 0, sizeof(program));
                rc = lower_program(&combined, cl, &program);
                if (rc == 0) {
                    program.classpath = combined_cp;
                    char path_buf[1024];
                    snprintf(path_buf, sizeof(path_buf), "%s/%s.class",
                             out_dir, cl->name);
                    ensure_parent_dirs(path_buf);
                    Buffer out;
                    buf_init(&out);
                    rc = cf_write_program(&program, &out);
                    if (rc == 0) {
                        rc = write_file(path_buf, out.data, out.len);
                        if (rc == 0)
                            printf("csgc: wrote %s (%zu bytes)\n", path_buf,
                                   out.len);
                    }
                    buf_free(&out);
                }
                ir_free(&program);
            }
            lower_set_shared_type_table(NULL, 0);
            lower_type_table_free(shared_decls, shared_decl_count);
            free(combined_cp);
        }
    }

    if (rc != 0) {
        /* 解析阶段失败可能还有未合并单元需要释放；已合并的单元已转移。 */
        for (int i = 0; i < parsed; i++) {
            if (units[i]) ast_free(units[i]);
        }
    }
    ast_free(&combined);
    names_clear_module_classes();
    for (int i = 0; i < mod_count; i++) free(mod_names[i]);
    free(mod_names);
    free(mod_decls);
    free(effective_cp);
    free(units);
    for (int i = 0; i < files.count; i++) free(files.items[i]);
    free(files.items);
    return rc;
}

int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *out_dir, const char *classpath,
                            int dump_ir, int dump_ast, int dump_class) {
    symtab_reset();
    size_t len = 0;
    uint8_t *text = read_file(src_path, &len);
    if (!text) {
        fprintf(stderr, "csgc: cannot read source file: %s\n", src_path);
        return -1;
    }

    TokenList tokens;
    memset(&tokens, 0, sizeof(tokens));
    int rc = lex_source((const char *)text, src_path, &tokens);
    free(text);
    if (rc != 0) {
        lex_free(&tokens);
        return -1;
    }

    AstProgram ast;
    memset(&ast, 0, sizeof(ast));
    rc = parse_program(tokens.items, tokens.count, src_path, &ast);
    lex_free(&tokens);
    if (rc != 0) {
        ast_free(&ast);
        return -1;
    }
    if (lombok_transform_program(&ast) != 0) {
        ast_free(&ast);
        return -1;
    }

    rc = sema_analyze(&ast, classpath);
    if (getenv("CSGC_DEBUG_ARGS")) fprintf(stderr, "SEMA_RC=%d\n", rc);
    if (rc != 0) {
        ast_free(&ast);
        return -1;
    }
    char *combined_cp = compiler_build_classpath(classpath);
    if (!combined_cp) {
        ast_free(&ast);
        return -1;
    }

    /* 多类编译单元：-o 只给了文件路径时，其余类写到该文件所在目录 */
    const char *out_root = out_dir;
    char out_root_buf[512];
    if (!out_root && ast.class_count > 1 && out_path) {
        out_root = dir_of(out_path, out_root_buf, sizeof(out_root_buf));
    }

    /* 主类：public 的那个，否则第一个（javac 的 public 类名须与文件名一致） */
    int primary = 0;
    for (int i = 0; i < ast.class_count; i++) {
        if (ast.classes[i].is_public) {
            primary = i;
            break;
        }
    }

    /* 共享类型表：单文件多类时同样只建一份（javac Symtab 思路）；
       单类情形也就是一次构建，行为等价。 */
    {
        int shared_decl_count = 0;
        IrTypeDecl *shared_decls = lower_build_type_table(&ast, &shared_decl_count);
        if (ast.class_count > 0 && !shared_decls) {
            free(combined_cp);
            ast_free(&ast);
            return -1;
        }
        lower_set_shared_type_table(shared_decls, shared_decl_count);
        for (int ci = 0; ci < ast.class_count && rc == 0; ci++) {
            const AstClass *cl = &ast.classes[ci];
            IrProgram program;
            memset(&program, 0, sizeof(program));
            rc = lower_program(&ast, cl, &program);
            if (getenv("CSGC_DEBUG_ARGS")) fprintf(stderr, "LOWER_RC=%d\n", rc);
            if (rc != 0) {
                ir_free(&program);
                break;
            }
            program.classpath = combined_cp;

            char path_buf[2048];
            const char *path = path_buf;
            if (out_root) {
                snprintf(path_buf, sizeof(path_buf), "%s/%s.class", out_root, cl->name);
            } else if (out_path) {
                snprintf(path_buf, sizeof(path_buf), "%s", out_path);
            } else {
                snprintf(path_buf, sizeof(path_buf), "%s.class", cl->name);
            }

            Buffer out;
            buf_init(&out);
            rc = cf_write_program(&program, &out);
            if (getenv("CSGC_DEBUG_ARGS")) fprintf(stderr, "WRITE_RC=%d cls=%s\n", rc, cl->name);
            if (rc == 0) {
                /* 包里的类写到 <out_root>/<pkg>/Name.class，父目录按需创建 */
                ensure_parent_dirs(path);
                rc = write_file(path, out.data, out.len);
                if (rc == 0) printf("csgc: wrote %s (%zu bytes)\n", path, out.len);
            }
            /* 多类时 -o 指向主类的别名路径，保持单类用法不变 */
            if (rc == 0 && out_root && out_path && ci == primary &&
                strcmp(path, out_path) != 0) {
                ensure_parent_dirs(out_path);
                rc = write_file(out_path, out.data, out.len);
                if (rc == 0) printf("csgc: wrote %s (%zu bytes)\n", out_path, out.len);
            }
            if (rc == 0 && (dump_ir || dump_ast || dump_class)) {
                rc = dump_sidecars(path, &ast, &program, dump_ir, dump_ast, dump_class);
            }
            buf_free(&out);
            ir_free(&program);
        }
        lower_set_shared_type_table(NULL, 0);
        lower_type_table_free(shared_decls, shared_decl_count);
    }

    free(combined_cp);
    ast_free(&ast);
    return rc;
}
