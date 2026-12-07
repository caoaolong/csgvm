#include "compiler.h"
#include "classfile.h"
#include "csg.h"
#include "ir.h"
#include "ir_json.h"
#include "lexer.h"
#include "parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 由 .class 路径推导 .json 路径：只替换最后一段路径里的扩展名；
   没有扩展名则追加。例：build/Main.class -> build/Main.json */
static void derive_json_path(const char *class_path, char *buf, size_t cap) {
    if (!class_path || cap == 0) return;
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
    snprintf(buf + n, cap - n, ".json");
}

int compile_source_to_class(const char *src_path, const char *out_path, int dump_ir) {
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

    IrProgram program;
    memset(&program, 0, sizeof(program));
    rc = parse_program(tokens.items, tokens.count, src_path, &program);
    lex_free(&tokens);
    if (rc != 0) return -1;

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

    /* 字节码生成成功后才导出 IR JSON；此时 IR 树仍完整（尚未 ir_free）。 */
    if (rc == 0 && dump_ir) {
        char json_path[512];
        derive_json_path(out_path, json_path, sizeof(json_path));
        char *json = ir_to_json(&program);
        if (!json || write_file(json_path, (const uint8_t *)json, strlen(json)) != 0) {
            fprintf(stderr, "csgc: cannot write IR JSON: %s\n", json_path);
            rc = -1;
        } else {
            printf("csgc: wrote %s (%zu bytes)\n", json_path, strlen(json));
        }
        ir_json_free(json);
    }
    buf_free(&out);
    ir_free(&program);
    return rc;
}
