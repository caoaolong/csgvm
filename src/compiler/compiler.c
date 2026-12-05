#include "compiler.h"
#include "classfile.h"
#include "csg.h"
#include "ir.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TOKENS 4096

typedef enum {
    TK_IDENT,
    TK_NUMBER,
    TK_LITERAL,
    TK_SYMBOL,
    TK_EOF
} TokenKind;

typedef struct {
    TokenKind kind;
    char text[128];
} Token;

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

static int is_tok(const Token *t, int n, int i, const char *s) {
    return i < n && t[i].kind != TK_LITERAL && t[i].kind != TK_EOF && strcmp(t[i].text, s) == 0;
}

static int find_tok(const Token *t, int n, const char *s, int from) {
    for (int i = from; i < n; i++) {
        if (is_tok(t, n, i, s)) return i;
    }
    return -1;
}

static int parse_program(const Token *t, int n, IrProgram *p) {
    memset(p, 0, sizeof(*p));

    int ci = find_tok(t, n, "class", 0);
    if (ci < 0 || ci + 1 >= n || t[ci + 1].kind != TK_IDENT) return -1;
    snprintf(p->class_name, sizeof(p->class_name), "%s", t[ci + 1].text);

    int mi = find_tok(t, n, "main", ci + 2);
    if (mi < 0) return -1;
    snprintf(p->method.method_name, sizeof(p->method.method_name), "%s", t[mi].text);
    const char *ret_type = (mi > 0 && t[mi - 1].kind == TK_IDENT) ? t[mi - 1].text : "void";
    p->method.returns_int = strcmp(ret_type, "int") == 0;

    int lp = mi + 1;
    if (!is_tok(t, n, lp, "(")) return -1;
    int rp = lp + 1;
    while (rp < n && !is_tok(t, n, rp, ")")) rp++;
    for (int i = lp + 1; i < rp; i++) {
        if (is_tok(t, n, i, "String")) p->method.has_string_args = 1;
    }

    int lb = rp + 1;
    while (lb < n && !is_tok(t, n, lb, "{")) lb++;
    if (lb >= n) return -1;
    int depth = 0;
    int end = lb;
    for (int i = lb; i < n; i++) {
        if (is_tok(t, n, i, "{")) depth++;
        else if (is_tok(t, n, i, "}")) {
            depth--;
            if (depth == 0) {
                end = i;
                break;
            }
        }
    }

    for (int i = lb + 1; i < end && p->method.stmt_count < IR_MAX_STMTS; i++) {
        if (is_tok(t, n, i, "return")) {
            int j = i + 1;
            int negative = 0;
            if (is_tok(t, n, j, "-")) {
                negative = 1;
                j++;
            }
            if (j < n && t[j].kind == TK_NUMBER) {
                long v = strtol(t[j].text, NULL, 10);
                IrStmt *s = &p->method.stmts[p->method.stmt_count++];
                s->kind = IR_STMT_RETURN_INT;
                s->value = negative ? (int32_t)-v : (int32_t)v;
                i = j;
            }
            continue;
        }
        if (is_tok(t, n, i, "System") && is_tok(t, n, i + 1, ".") &&
            is_tok(t, n, i + 2, "out") && is_tok(t, n, i + 3, ".") &&
            is_tok(t, n, i + 4, "println") && is_tok(t, n, i + 5, "(")) {
            int j = i + 6;
            int negative = 0;
            if (is_tok(t, n, j, "-")) {
                negative = 1;
                j++;
            }
            if (j < n && t[j].kind == TK_NUMBER) {
                long v = strtol(t[j].text, NULL, 10);
                IrStmt *s = &p->method.stmts[p->method.stmt_count++];
                s->kind = IR_STMT_PRINT_INT;
                s->value = negative ? (int32_t)-v : (int32_t)v;
                while (j < n && !is_tok(t, n, j, ")")) j++;
                i = j;
            }
        }
    }
    return 0;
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
