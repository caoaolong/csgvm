#include "lexer.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *src;
    const char *src_name;
    const char *p;
    int line;
    int col;
    Token *items;
    int count;
    int cap;
} Lexer;

static int ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_' || c == '$';
}

static int ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '$';
}

static void advance(Lexer *lx) {
    if (*lx->p == '\n') {
        lx->line++;
        lx->col = 1;
    } else {
        lx->col++;
    }
    lx->p++;
}

static int push(Lexer *lx, TokenKind kind, const char *text, size_t len,
                int line, int col) {
    if (lx->count >= lx->cap) {
        int cap = lx->cap ? lx->cap * 2 : 256;
        Token *tmp = realloc(lx->items, (size_t)cap * sizeof(*tmp));
        if (!tmp) return -1;
        lx->items = tmp;
        lx->cap = cap;
    }
    char *copy = malloc(len + 1);
    if (!copy) return -1;
    if (len > 0) memcpy(copy, text, len);
    copy[len] = 0;
    lx->items[lx->count].kind = kind;
    lx->items[lx->count].text = copy;
    lx->items[lx->count].line = line;
    lx->items[lx->count].col = col;
    lx->count++;
    return 0;
}

static int lex_error(Lexer *lx, const char *msg) {
    fprintf(stderr, "%s:%d:%d: error: %s\n", lx->src_name, lx->line, lx->col, msg);
    return -1;
}

int lex_source(const char *src, const char *src_name, TokenList *out) {
    Lexer lx;
    memset(&lx, 0, sizeof(lx));
    lx.src = src;
    lx.src_name = src_name ? src_name : "<input>";
    lx.p = src;
    lx.line = 1;
    lx.col = 1;
    /* 跳过 UTF-8 BOM（Windows 编辑器保存的源文件常见） */
    if ((unsigned char)lx.p[0] == 0xEF && (unsigned char)lx.p[1] == 0xBB &&
        (unsigned char)lx.p[2] == 0xBF)
        lx.p += 3;

    int failed = 0;
    while (*lx.p && !failed) {
        if (isspace((unsigned char)*lx.p)) {
            advance(&lx);
            continue;
        }
        if (lx.p[0] == '/' && lx.p[1] == '/') {
            while (*lx.p && *lx.p != '\n') advance(&lx);
            continue;
        }
        if (lx.p[0] == '/' && lx.p[1] == '*') {
            int start_line = lx.line;
            int start_col = lx.col;
            advance(&lx);
            advance(&lx);
            while (*lx.p && !(lx.p[0] == '*' && lx.p[1] == '/')) advance(&lx);
            if (!*lx.p) {
                lx.line = start_line;
                lx.col = start_col;
                failed = lex_error(&lx, "unterminated block comment") != 0;
                break;
            }
            advance(&lx);
            advance(&lx);
            continue;
        }

        int line = lx.line;
        int col = lx.col;

        if (ident_start(*lx.p)) {
            const char *start = lx.p;
            while (ident_char(*lx.p)) advance(&lx);
            if (push(&lx, TK_IDENT, start, (size_t)(lx.p - start), line, col) != 0) {
                failed = 1;
                break;
            }
            continue;
        }
        if (*lx.p == '"' && lx.p[1] == '"' && lx.p[2] == '"') {
            const char *start = lx.p;
            advance(&lx); advance(&lx); advance(&lx);
            int closed = 0;
            while (*lx.p) {
                if (*lx.p == '\\' && lx.p[1]) {
                    advance(&lx); advance(&lx);
                    continue;
                }
                if (lx.p[0] == '"' && lx.p[1] == '"' && lx.p[2] == '"') {
                    advance(&lx); advance(&lx); advance(&lx);
                    closed = 1;
                    break;
                }
                advance(&lx);
            }
            if (!closed) {
                lx.line = line; lx.col = col;
                failed = lex_error(&lx, "unterminated text block") != 0;
                break;
            }
            if (push(&lx, TK_LITERAL, start, (size_t)(lx.p - start), line, col) != 0) {
                failed = 1; break;
            }
            continue;
        }
        if (isdigit((unsigned char)*lx.p) ||
            (*lx.p == '.' && isdigit((unsigned char)lx.p[1]))) {
            const char *start = lx.p;
            int is_floatish = 0;
            if (*lx.p == '0' && (lx.p[1] == 'x' || lx.p[1] == 'X')) {
                advance(&lx); advance(&lx);
                while (isxdigit((unsigned char)*lx.p) || *lx.p == '_') advance(&lx);
                if (*lx.p == '.') {
                    is_floatish = 1;
                    advance(&lx);
                    while (isxdigit((unsigned char)*lx.p) || *lx.p == '_') advance(&lx);
                }
                if (*lx.p == 'p' || *lx.p == 'P') {
                    is_floatish = 1;
                    advance(&lx);
                    if (*lx.p == '+' || *lx.p == '-') advance(&lx);
                    if (!isdigit((unsigned char)*lx.p)) {
                        lx.line = line; lx.col = col;
                        failed = lex_error(&lx, "invalid hex float literal exponent") != 0;
                        break;
                    }
                    while (isdigit((unsigned char)*lx.p) || *lx.p == '_') advance(&lx);
                }
                if (*lx.p == 'f' || *lx.p == 'F' || *lx.p == 'd' || *lx.p == 'D') advance(&lx);
                else if (*lx.p == 'L' || *lx.p == 'l') {
                    if (is_floatish) {
                        lx.line = line; lx.col = col;
                        failed = lex_error(&lx, "floating literal cannot use L suffix") != 0;
                        break;
                    }
                    advance(&lx);
                }
                if (push(&lx, TK_NUMBER, start, (size_t)(lx.p - start), line, col) != 0) {
                    failed = 1; break;
                }
                continue;
            }
            if (*lx.p == '0' && (lx.p[1] == 'b' || lx.p[1] == 'B')) {
                advance(&lx); advance(&lx);
                while (*lx.p == '0' || *lx.p == '1' || *lx.p == '_') advance(&lx);
                if (*lx.p == 'L' || *lx.p == 'l') advance(&lx);
                if (push(&lx, TK_NUMBER, start, (size_t)(lx.p - start), line, col) != 0) {
                    failed = 1; break;
                }
                continue;
            }
            while (isdigit((unsigned char)*lx.p) || *lx.p == '_') advance(&lx);
            if (*lx.p == '.') {
                is_floatish = 1;
                advance(&lx);
                while (isdigit((unsigned char)*lx.p) || *lx.p == '_') advance(&lx);
            }
            if (*lx.p == 'e' || *lx.p == 'E') {
                is_floatish = 1;
                advance(&lx);
                if (*lx.p == '+' || *lx.p == '-') advance(&lx);
                if (!isdigit((unsigned char)*lx.p)) {
                    lx.line = line;
                    lx.col = col;
                    failed = lex_error(&lx, "invalid float literal exponent") != 0;
                    break;
                }
                while (isdigit((unsigned char)*lx.p) || *lx.p == '_') advance(&lx);
            }
            if (*lx.p == 'f' || *lx.p == 'F' || *lx.p == 'd' || *lx.p == 'D') {
                advance(&lx);
            } else if (*lx.p == 'L' || *lx.p == 'l') {
                if (is_floatish) {
                    lx.line = line;
                    lx.col = col;
                    failed = lex_error(&lx, "floating literal cannot use L suffix") != 0;
                    break;
                }
                advance(&lx);
            }
            /* 裸小数/指数字面量保留在 token 文本里，parser 按 double 解析 */
            if (push(&lx, TK_NUMBER, start, (size_t)(lx.p - start), line, col) != 0) {
                failed = 1;
                break;
            }
            continue;
        }
        if (*lx.p == '"' || *lx.p == '\'') {
            char quote = *lx.p;
            const char *start = lx.p;
            advance(&lx);
            int closed = 0;
            while (*lx.p) {
                if (*lx.p == '\\' && lx.p[1]) {
                    advance(&lx);
                    advance(&lx);
                    continue;
                }
                if (*lx.p == quote) {
                    advance(&lx);
                    closed = 1;
                    break;
                }
                advance(&lx);
            }
            if (!closed) {
                lx.line = line;
                lx.col = col;
                failed = lex_error(&lx, "unterminated literal") != 0;
                break;
            }
            if (push(&lx, TK_LITERAL, start, (size_t)(lx.p - start), line, col) != 0) {
                failed = 1;
                break;
            }
            continue;
        }

        {
            char one = *lx.p;
            advance(&lx);
            if (push(&lx, TK_SYMBOL, &one, 1, line, col) != 0) {
                failed = 1;
                break;
            }
        }
    }

    if (!failed) {
        if (push(&lx, TK_EOF, "", 0, lx.line, lx.col) != 0) failed = 1;
    }
    if (failed) {
        for (int i = 0; i < lx.count; i++) free(lx.items[i].text);
        free(lx.items);
        return -1;
    }
    out->items = lx.items;
    out->count = lx.count;
    return 0;
}

void lex_free(TokenList *list) {
    if (!list) return;
    for (int i = 0; i < list->count; i++) free(list->items[i].text);
    free(list->items);
    list->items = NULL;
    list->count = 0;
}

const char *lex_kind_name(TokenKind kind) {
    switch (kind) {
        case TK_IDENT: return "identifier";
        case TK_NUMBER: return "number";
        case TK_LITERAL: return "literal";
        case TK_SYMBOL: return "symbol";
        case TK_EOF: return "eof";
        default: return "unknown";
    }
}
