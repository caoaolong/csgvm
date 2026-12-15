#include "compiler.h"
#include "ast.h"
#include "ast_json.h"
#include "class_json.h"
#include "classfile.h"
#include "csg.h"
#include "ir.h"
#include "ir_json.h"
#include "lexer.h"
#include "lower.h"
#include "parser.h"
#include "sema.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32) && !defined(__CYGWIN__)
#include <direct.h>
#define CSG_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define CSG_MKDIR(p) mkdir((p), 0755)
#endif

/* 由输出路径推导旁路文件：替换最后一段扩展名为 suffix
   （如 ".ir.json" / ".ast.json" / ".class.json"）；
   没有扩展名则追加。例：build/Main.class + ".class.json" -> build/Main.class.json */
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

/* 从一个文件路径取出所在目录；没有分隔符时返回 "." */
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

/* 递归创建目录（相当于 mkdir -p）：path 是文件路径，只建它所在的部分 */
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
        if (cf_read(bytes, len, &cf) != 0) {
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
        cf_free(&cf);
        free(bytes);
        if (rc != 0) return -1;
    }
    return 0;
}

int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *out_dir, const char *classpath,
                            int dump_ir, int dump_ast, int dump_class) {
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

    rc = sema_analyze(&ast, classpath);
    if (rc != 0) {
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

    for (int ci = 0; ci < ast.class_count && rc == 0; ci++) {
        const AstClass *cl = &ast.classes[ci];
        IrProgram program;
        memset(&program, 0, sizeof(program));
        rc = lower_program(&ast, cl, &program);
        if (rc != 0) {
            ir_free(&program);
            break;
        }

        char path_buf[512];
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

    ast_free(&ast);
    return rc;
}
