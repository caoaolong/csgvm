#include "compiler.h"
#include "classfile.h"
#include "csg.h"
#include "ir.h"
#include "lexer.h"
#include "parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int compile_source_to_class(const char *src_path, const char *out_path) {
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

    Buffer out;
    buf_init(&out);
    rc = cf_write_program(&program, &out);
    if (rc == 0) {
        char default_path[256];
        if (!out_path) {
            snprintf(default_path, sizeof(default_path), "%s.class",
                     program.class_name);
            out_path = default_path;
        }
        rc = write_file(out_path, out.data, out.len);
        if (rc == 0) printf("csgc: wrote %s (%zu bytes)\n", out_path, out.len);
    }
    buf_free(&out);
    ir_free(&program);
    return rc;
}
