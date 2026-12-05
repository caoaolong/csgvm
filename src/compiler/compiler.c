#include "compiler.h"
#include "classfile.h"
#include "csg.h"
#include "ir.h"
#include "lexer.h"
#include "parser.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_' || c == '$';
}

static int ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '$';
}

static int tokenize(const char *src, Token *t, int cap) {
    int n = 0;
    const char *p = src;
    while (*p && n < cap) {
        if (isspace((unsigned char)*p)) {
            p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) p++;
            if (*p) p += 2;
            continue;
        }
        if (ident_start(*p)) {
            size_t k = 0;
            while (ident_char(*p) && k + 1 < sizeof(t[n].text)) t[n].text[k++] = *p++;
            t[n].text[k] = 0;
            t[n].kind = TK_IDENT;
            n++;
            continue;
        }
        if (isdigit((unsigned char)*p)) {
            size_t k = 0;
            while (isdigit((unsigned char)*p) && k + 1 < sizeof(t[n].text)) t[n].text[k++] = *p++;
            t[n].text[k] = 0;
            t[n].kind = TK_NUMBER;
            n++;
            continue;
        }
        if (*p == '"' || *p == '\'') {
            char quote = *p;
            size_t k = 0;
            t[n].text[k++] = *p++;
            while (*p && k + 1 < sizeof(t[n].text)) {
                t[n].text[k++] = *p++;
                if (t[n].text[k - 1] == '\\' && *p) t[n].text[k++] = *p++;
                else if (t[n].text[k - 1] == quote) break;
            }
            t[n].text[k] = 0;
            t[n].kind = TK_LITERAL;
            n++;
            continue;
        }
        t[n].text[0] = *p++;
        t[n].text[1] = 0;
        t[n].kind = TK_SYMBOL;
        n++;
    }
    t[n].kind = TK_EOF;
    t[n].text[0] = 0;
    return n;
}

int compile_source_to_class(const char *src_path, const char *out_path) {
    size_t len = 0;
    uint8_t *text = read_file(src_path, &len);
    if (!text) return -1;

    Token tokens[MAX_TOKENS];
    int nt = tokenize((const char *)text, tokens, MAX_TOKENS);
    IrProgram program;
    int rc = parse_program(tokens, nt, &program);
    free(text);
    if (rc != 0) {
        fprintf(stderr, "csgc: unsupported Java source: %s\n", src_path);
        return -1;
    }

    Buffer out;
    buf_init(&out);
    rc = cf_write_program(&program, &out);
    if (rc == 0) {
        char default_path[256];
        if (!out_path) {
            snprintf(default_path, sizeof(default_path), "%s.class", program.class_name);
            out_path = default_path;
        }
        rc = write_file(out_path, out.data, out.len);
        if (rc == 0) printf("csgc: wrote %s (%zu bytes)\n", out_path, out.len);
    }
    buf_free(&out);
    return rc;
}
