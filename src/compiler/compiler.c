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

int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *classpath, int dump_ir, int dump_ast,
                            int dump_class) {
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

    IrProgram program;
    memset(&program, 0, sizeof(program));
    rc = lower_program(&ast, &program);
    if (rc != 0) {
        ast_free(&ast);
        ir_free(&program);
        return -1;
    }

    char default_path[512];
    if (!out_path) {
        snprintf(default_path, sizeof(default_path), "%s.class",
                 program.class_name ? program.class_name : "Main");
        out_path = default_path;
    }

    Buffer out;
    buf_init(&out);
    rc = cf_write_program(&program, &out);
    if (rc == 0) {
        rc = write_file(out_path, out.data, out.len);
        if (rc == 0) printf("csgc: wrote %s (%zu bytes)\n", out_path, out.len);
    }

    /* 字节码生成成功后才导出；此时 AST / IR 树仍完整。 */
    if (rc == 0 && dump_ast) {
        char json_path[512];
        derive_sidecar_path(out_path, ".ast.json", json_path, sizeof(json_path));
        char *json = ast_to_json(&ast);
        if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
            fprintf(stderr, "csgc: cannot write AST JSON: %s\n", json_path);
            rc = -1;
        } else {
            printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        }
        ast_json_free(json);
    }
    if (rc == 0 && dump_ir) {
        char json_path[512];
        derive_sidecar_path(out_path, ".ir.json", json_path, sizeof(json_path));
        char *json = ir_to_json(&program);
        if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
            fprintf(stderr, "csgc: cannot write IR JSON: %s\n", json_path);
            rc = -1;
        } else {
            printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        }
        ir_json_free(json);
    }
    if (rc == 0 && dump_class) {
        char json_path[512];
        derive_sidecar_path(out_path, ".class.json", json_path, sizeof(json_path));
        ClassFile cf;
        memset(&cf, 0, sizeof(cf));
        char *json = NULL;
        if (cf_read(out.data, out.len, &cf) != 0) {
            fprintf(stderr, "csgc: cannot parse class for JSON: %s\n", out_path);
            rc = -1;
        } else {
            json = class_to_json(&cf);
            if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
                fprintf(stderr, "csgc: cannot write Class JSON: %s\n", json_path);
                rc = -1;
            } else {
                printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
            }
            class_json_free(json);
            cf_free(&cf);
        }
    }
    buf_free(&out);
    ast_free(&ast);
    ir_free(&program);
    return rc;
}
