#include "parser.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

static AstExpr *new_node(AstExprKind kind) {
    AstExpr *e = ast_alloc_expr();
    if (!e) return NULL;
    e->kind = kind;
    return e;
}

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

typedef struct {
    const Token *t;
    int n;
    int pos;
    const char *src_name;
    AstProgram *p;
    int failed;
} Parser;

static void parse_stmt(Parser *ps, AstStmt *out);
static AstBlock parse_block(Parser *ps);
static AstBlock parse_switch_body(Parser *ps);
static void parse_switch(Parser *ps, AstStmt *out);
static AstExpr *parse_expr(Parser *ps);
static int parse_type(Parser *ps, AstTypeRef *out);
static char *parse_qualified_name(Parser *ps);
static int qualified_call_ahead(Parser *ps);
static void parse_for(Parser *ps, AstStmt *out);

/* instanceof / 强转右侧的类型名：本单元类、String/Object、单类型 import 的简单名 */
static int parser_is_type_name(const Parser *ps, const char *name) {
    static const char *const implicit_java_lang[] = {
        "Boolean", "Byte", "Character", "Double", "Float", "Integer",
        "Long", "Number", "Short"
    };
    if (!name) return 0;
    if (strcmp(name, "String") == 0 || strcmp(name, "Object") == 0) return 1;
    for (size_t i = 0; i < sizeof(implicit_java_lang) / sizeof(implicit_java_lang[0]); i++) {
        if (strcmp(name, implicit_java_lang[i]) == 0) return 1;
    }
    if (ast_find_class(ps->p, name) != NULL) return 1;
    for (int i = 0; i < ps->p->import_count; i++) {
        const AstImport *im = &ps->p->imports[i];
        if (!im->name) continue;
        /* 按需导入的候选简单名在 parser 阶段无法枚举，先放行，由 names 阶段解析 */
        if (im->is_wildcard) return 1;
        const char *dot = strrchr(im->name, '.');
        const char *simple = dot ? dot + 1 : im->name;
        if (strcmp(simple, name) == 0) return 1;
    }
    return 0;
}

static int tok_is(const Parser *ps, int i, const char *s) {
    return i >= 0 && i < ps->n && ps->t[i].kind != TK_LITERAL &&
           ps->t[i].kind != TK_EOF && strcmp(ps->t[i].text, s) == 0;
}

static int cur_is(const Parser *ps, const char *s) {
    return tok_is(ps, ps->pos, s);
}

static int accept(Parser *ps, const char *s) {
    if (!cur_is(ps, s)) return 0;
    ps->pos++;
    return 1;
}

/* 词法把多字符符号拆成单 token；这里识别 +=、<<=、>>>= 等复合赋值。
   成功时返回 '=' 所在下标，并填写二元操作；失败返回 0。 */
static int compound_op_at(const Parser *ps, int p, AstBinOp *op, int *eq_pos) {
    if (!ps || !op || !eq_pos || p < 0 || p >= ps->n) return 0;
    struct Pair { const char *sym; AstBinOp op; };
    static const struct Pair one_char[] = {
        {"+", AST_OP_ADD}, {"-", AST_OP_SUB}, {"*", AST_OP_MUL},
        {"/", AST_OP_DIV}, {"%", AST_OP_REM}, {"&", AST_OP_AND},
        {"|", AST_OP_OR},  {"^", AST_OP_XOR}
    };
    for (size_t i = 0; i < sizeof(one_char) / sizeof(one_char[0]); i++) {
        if (tok_is(ps, p, one_char[i].sym) && tok_is(ps, p + 1, "=")) {
            *op = one_char[i].op;
            *eq_pos = p + 1;
            return 1;
        }
    }
    if (tok_is(ps, p, "<") && tok_is(ps, p + 1, "<") &&
        tok_is(ps, p + 2, "=")) {
        *op = AST_OP_SHL; *eq_pos = p + 2; return 1;
    }
    if (tok_is(ps, p, ">") && tok_is(ps, p + 1, ">") &&
        tok_is(ps, p + 2, "=")) {
        *op = AST_OP_SHR; *eq_pos = p + 2; return 1;
    }
    if (tok_is(ps, p, ">") && tok_is(ps, p + 1, ">") &&
        tok_is(ps, p + 2, ">") && tok_is(ps, p + 3, "=")) {
        *op = AST_OP_USHR; *eq_pos = p + 3; return 1;
    }
    return 0;
}

/* 词法器不保留空白；只有同一行且列相邻的两个 +/- 才组成 ++/--，
   避免把 i + +j 误识别成自增。 */
static int incdec_pair_at(const Parser *ps, int p, char op) {
    const char sym[2] = {op, '\0'};
    if (p < 0 || p + 1 >= ps->n) return 0;
    const Token *a = &ps->t[p];
    const Token *b = &ps->t[p + 1];
    return a->text && strcmp(a->text, sym) == 0 &&
           b->text && strcmp(b->text, sym) == 0 &&
           a->line == b->line && b->col == a->col + 1;
}

/* 语句层只提前接管“自增/自减本身就是表达式语句”的情况。
   x = i++、a[i] = i++ 等仍走既有赋值语句，避免误吞 RHS 中的 INC。 */
static int incdec_stmt_ahead(const Parser *ps) {
    int depth = 0;
    for (int p = ps->pos; p < ps->n; p++) {
        const char *s = ps->t[p].text;
        if (depth == 0 && (!s || strcmp(s, ";") == 0 || strcmp(s, ")") == 0)) break;
        if (!s) continue;
        if (strcmp(s, "(") == 0 || strcmp(s, "[") == 0) {
            depth++;
        } else if (strcmp(s, ")") == 0 || strcmp(s, "]") == 0) {
            if (depth > 0) depth--;
        } else if (depth == 0 && strcmp(s, "=") == 0) {
            return 0;
        }
        if (incdec_pair_at(ps, p, '+') || incdec_pair_at(ps, p, '-')) return 1;
    }
    return 0;
}

/* 数组类型 → JVM 二进制名（描述符）；非数组返回 NULL */
static const char *array_ty_binary_name(AstType kind) {
    switch (kind) {
        case AST_TY_INT_ARRAY: return "[I";
        case AST_TY_LONG_ARRAY: return "[J";
        case AST_TY_FLOAT_ARRAY: return "[F";
        case AST_TY_DOUBLE_ARRAY: return "[D";
        case AST_TY_BYTE_ARRAY: return "[B";
        case AST_TY_CHAR_ARRAY: return "[C";
        case AST_TY_SHORT_ARRAY: return "[S";
        case AST_TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case AST_TY_INT_ARRAY2: return "[[I";
        case AST_TY_LONG_ARRAY2: return "[[J";
        case AST_TY_FLOAT_ARRAY2: return "[[F";
        case AST_TY_DOUBLE_ARRAY2: return "[[D";
        case AST_TY_BYTE_ARRAY2: return "[[B";
        case AST_TY_CHAR_ARRAY2: return "[[C";
        case AST_TY_SHORT_ARRAY2: return "[[S";
        case AST_TY_STRING_ARRAY2: return "[[Ljava/lang/String;";
        case AST_TY_INT_ARRAY3: return "[[[I";
        case AST_TY_LONG_ARRAY3: return "[[[J";
        case AST_TY_FLOAT_ARRAY3: return "[[[F";
        case AST_TY_DOUBLE_ARRAY3: return "[[[D";
        case AST_TY_BYTE_ARRAY3: return "[[[B";
        case AST_TY_CHAR_ARRAY3: return "[[[C";
        case AST_TY_SHORT_ARRAY3: return "[[[S";
        case AST_TY_STRING_ARRAY3: return "[[[Ljava/lang/String;";
        default: return NULL;
    }
}

/* 试解析 instanceof/引用强转目标：成功返回 malloc 字符串（类名或 [I 等），失败回滚 pos */
static char *try_parse_typeop_type(Parser *ps) {
    int save = ps->pos;
    AstType one = AST_TY_VOID, two = AST_TY_VOID;
    int is_prim = 0;

    AstType three = AST_TY_VOID;
    if (accept(ps, "int")) {
        one = AST_TY_INT_ARRAY; two = AST_TY_INT_ARRAY2; three = AST_TY_INT_ARRAY3; is_prim = 1;
    } else if (accept(ps, "long")) {
        one = AST_TY_LONG_ARRAY; two = AST_TY_LONG_ARRAY2; three = AST_TY_LONG_ARRAY3; is_prim = 1;
    } else if (accept(ps, "float")) {
        one = AST_TY_FLOAT_ARRAY; two = AST_TY_FLOAT_ARRAY2; three = AST_TY_FLOAT_ARRAY3; is_prim = 1;
    } else if (accept(ps, "double")) {
        one = AST_TY_DOUBLE_ARRAY; two = AST_TY_DOUBLE_ARRAY2; three = AST_TY_DOUBLE_ARRAY3; is_prim = 1;
    } else if (accept(ps, "byte")) {
        one = AST_TY_BYTE_ARRAY; two = AST_TY_BYTE_ARRAY2; three = AST_TY_BYTE_ARRAY3; is_prim = 1;
    } else if (accept(ps, "char")) {
        one = AST_TY_CHAR_ARRAY; two = AST_TY_CHAR_ARRAY2; three = AST_TY_CHAR_ARRAY3; is_prim = 1;
    } else if (accept(ps, "short")) {
        one = AST_TY_SHORT_ARRAY; two = AST_TY_SHORT_ARRAY2; three = AST_TY_SHORT_ARRAY3; is_prim = 1;
    } else if (accept(ps, "String")) {
        if (!accept(ps, "[")) return dup_text("String");
        one = AST_TY_STRING_ARRAY; two = AST_TY_STRING_ARRAY2; three = AST_TY_STRING_ARRAY3;
    } else if (accept(ps, "Object")) {
        if (!accept(ps, "[")) return dup_text("Object");
        /* 直接产出 JVM 数组二进制名 */
        if (!accept(ps, "]")) { ps->pos = save; return NULL; }
        if (accept(ps, "[")) {
            if (!accept(ps, "]")) { ps->pos = save; return NULL; }
            if (accept(ps, "[")) {
                if (!accept(ps, "]") || accept(ps, "[")) { ps->pos = save; return NULL; }
                return dup_text("[[[Ljava/lang/Object;");
            }
            return dup_text("[[Ljava/lang/Object;");
        }
        return dup_text("[Ljava/lang/Object;");
    } else if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
               parser_is_type_name(ps, ps->t[ps->pos].text)) {
        const char *name = ps->t[ps->pos].text;
        ps->pos++;
        if (accept(ps, "[")) {
            char buf[256];
            const char *bin = name;
            if (strcmp(name, "String") == 0) bin = "java/lang/String";
            else if (strcmp(name, "Object") == 0) bin = "java/lang/Object";
            if (!accept(ps, "]")) { ps->pos = save; return NULL; }
            if (accept(ps, "[")) {
                if (!accept(ps, "]")) { ps->pos = save; return NULL; }
                if (accept(ps, "[")) {
                    if (!accept(ps, "]") || accept(ps, "[")) { ps->pos = save; return NULL; }
                    snprintf(buf, sizeof(buf), "[[[L%s;", bin);
                } else {
                    snprintf(buf, sizeof(buf), "[[L%s;", bin);
                }
            } else {
                snprintf(buf, sizeof(buf), "[L%s;", bin);
            }
            return dup_text(buf);
        }
        return dup_text(name);
    } else {
        return NULL;
    }

    if (is_prim && !accept(ps, "[")) {
        ps->pos = save;
        return NULL;
    }
    if (!accept(ps, "]")) {
        ps->pos = save;
        return NULL;
    }
    AstType kind = one;
    if (accept(ps, "[")) {
        if (!accept(ps, "]")) {
            ps->pos = save;
            return NULL;
        }
        kind = two;
        if (accept(ps, "[")) {
            if (!accept(ps, "]") || accept(ps, "[") || three == AST_TY_VOID) {
                ps->pos = save;
                return NULL;
            }
            kind = three;
        }
    }
    const char *bin = array_ty_binary_name(kind);
    if (!bin) {
        ps->pos = save;
        return NULL;
    }
    return dup_text(bin);
}

static int accept2(Parser *ps, const char *a, const char *b) {
    if (!tok_is(ps, ps->pos, a) || !tok_is(ps, ps->pos + 1, b)) return 0;
    ps->pos += 2;
    return 1;
}

static int accept3(Parser *ps, const char *a, const char *b, const char *c) {
    if (!tok_is(ps, ps->pos, a) || !tok_is(ps, ps->pos + 1, b) ||
        !tok_is(ps, ps->pos + 2, c)) {
        return 0;
    }
    ps->pos += 3;
    return 1;
}

static const Token *cur_tok(const Parser *ps) {
    int i = ps->pos < ps->n ? ps->pos : ps->n - 1;
    if (i < 0) i = 0;
    return &ps->t[i];
}

static void fail_at(Parser *ps, int line, int col, const char *msg) {
    if (ps->failed) return;
    fprintf(stderr, "%s:%d:%d: error: %s\n", ps->src_name, line, col, msg);
    ps->failed = 1;
}

static void fail(Parser *ps, const char *msg) {
    const Token *t = cur_tok(ps);
    fail_at(ps, t->line, t->col, msg);
}

static void expect(Parser *ps, const char *s) {
    if (accept(ps, s)) return;
    char msg[96];
    snprintf(msg, sizeof(msg), "expected '%s'", s);
    fail(ps, msg);
}

static int find_tok(const Token *t, int n, const char *s, int from) {
    for (int i = from; i < n; i++) {
        if (t[i].kind == TK_LITERAL || t[i].kind == TK_EOF) continue;
        if (strcmp(t[i].text, s) == 0) return i;
    }
    return -1;
}

static char *decode_quoted(const char *tok, char quote) {
    const char *p = tok;
    if (!p) return NULL;
    if (*p == quote) p++;
    /* 转义只会变短，\uXXXX 最多展开成 3 字节的 UTF-8，留 4 字节余量足够 */
    size_t cap = strlen(p) + 5;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t k = 0;
    while (*p && k + 1 < cap) {
        if (*p == quote) break;
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u') {
                /* \uXXXX：Java 的 Unicode 转义，写成 UTF-8 放进字符串 */
                unsigned cp = 0;
                int digits = 0;
                while (digits < 4 && isxdigit((unsigned char)p[1])) {
                    char c = p[1];
                    int v = (c >= '0' && c <= '9') ? c - '0'
                            : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                                                     : c - 'A' + 10;
                    cp = (cp << 4) | (unsigned)v;
                    p++;
                    digits++;
                }
                if (digits != 4) {
                    free(out);
                    return NULL;
                }
                if (cp < 0x80) {
                    out[k++] = (char)cp;
                } else if (cp < 0x800) {
                    out[k++] = (char)(0xC0 | (cp >> 6));
                    out[k++] = (char)(0x80 | (cp & 0x3F));
                } else {
                    out[k++] = (char)(0xE0 | (cp >> 12));
                    out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    out[k++] = (char)(0x80 | (cp & 0x3F));
                }
                p++;
                continue;
            }
            switch (*p) {
                case 'n': out[k++] = '\n'; break;
                case 't': out[k++] = '\t'; break;
                case 'r': out[k++] = '\r'; break;
                case 'b': out[k++] = '\b'; break;
                case 'f': out[k++] = '\f'; break;
                case '0': out[k++] = '\0'; break;
                default: out[k++] = *p; break;
            }
            p++;
        } else {
            out[k++] = *p++;
        }
    }
    out[k] = 0;
    return out;
}

static char *decode_string(const char *tok) {
    return decode_quoted(tok, '"');
}

/* 解码字符字面量。Java char 是一个 UTF-16 代码单元；教学编译器暂不允许
   补充平面字符（需要两个 char），普通 BMP 字符和转义均可。 */
static int decode_char_literal(const char *tok, uint16_t *out) {
    if (!tok || tok[0] != '\'') return -1;
    char *s = decode_quoted(tok, '\'');
    if (!s) return -1;

    unsigned int cp = 0;
    size_t len = strlen(s);
    size_t used = 0;
    unsigned char b = (unsigned char)s[0];
    if (len == 0) {
        free(s);
        return -1;
    }
    if (b < 0x80) {
        cp = b;
        used = 1;
    } else if ((b & 0xE0) == 0xC0 && len >= 2) {
        cp = b & 0x1F;
        used = 2;
    } else if ((b & 0xF0) == 0xE0 && len >= 3) {
        cp = b & 0x0F;
        used = 3;
    } else if ((b & 0xF8) == 0xF0 && len >= 4) {
        cp = b & 0x07;
        used = 4;
    } else {
        free(s);
        return -1;
    }
    for (size_t i = 1; i < used; i++) {
        unsigned char cb = (unsigned char)s[i];
        if ((cb & 0xC0) != 0x80) {
            free(s);
            return -1;
        }
        cp = (cp << 6) | (cb & 0x3F);
    }
    if (used != len || cp > 0xFFFF) {
        free(s);
        return -1;
    }
    free(s);
    *out = (uint16_t)cp;
    return 0;
}

static void mark_pos(AstExpr *e, const Token *t) {
    if (!e || !t) return;
    e->line = t->line;
    e->col = t->col;
}

/* '(' [expr {',' expr}] ')'：实参表。返回 0 成功（*count 已填好）。
   实参指针数组由调用方经由 AST 释放链统一 free。 */
static int parse_arg_list(Parser *ps, AstExpr ***args, int *count) {
    *args = NULL;
    *count = 0;
    if (!accept(ps, "(")) {
        fail(ps, "expected '('");
        return -1;
    }
    int cap = 0;
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
        AstExpr *arg = parse_expr(ps);
        if (!arg) return -1;
        if (*count >= cap) {
            cap = cap ? cap * 2 : 4;
            AstExpr **tmp = realloc(*args, (size_t)cap * sizeof(AstExpr *));
            if (!tmp) { fail(ps, "out of memory"); return -1; }
            *args = tmp;
        }
        (*args)[(*count)++] = arg;
        if (!accept(ps, ",")) break;
    }
    expect(ps, ")");
    return ps->failed ? -1 : 0;
}

static AstExpr *make_bin(AstBinOp op, AstExpr *lhs, AstExpr *rhs) {
    AstExpr *e = new_node(AST_EX_BIN);
    if (!e) return NULL;
    e->u.bin.op = op;
    e->u.bin.lhs = lhs;
    e->u.bin.rhs = rhs;
    if (lhs) {
        e->line = lhs->line;
        e->col = lhs->col;
    }
    return e;
}

static AstExpr *make_cmp(AstCmpOp op, AstExpr *lhs, AstExpr *rhs) {
    AstExpr *e = new_node(AST_EX_CMP);
    if (!e) return NULL;
    e->u.cmp.op = op;
    e->u.cmp.lhs = lhs;
    e->u.cmp.rhs = rhs;
    if (lhs) {
        e->line = lhs->line;
        e->col = lhs->col;
    }
    return e;
}

/* 判断 pos 处是否是 lambda 的箭头 "->"（lexer 把两个字符拆成两个 token） */
static int arrow_at(const Parser *ps, int pos) {
    return tok_is(ps, pos, "-") && tok_is(ps, pos + 1, ">");
}

/* 前瞻：当前位置是否以 lambda 表达式开头。括号要配平，避免把 (a+b) 当形参表。 */
static int lambda_ahead(const Parser *ps) {
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        arrow_at(ps, ps->pos + 1)) {
        return 1;
    }
    if (!cur_is(ps, "(")) return 0;
    int depth = 0;
    for (int i = ps->pos; i < ps->n; i++) {
        if (ps->t[i].kind == TK_EOF) break;
        if (strcmp(ps->t[i].text, "(") == 0) {
            depth++;
        } else if (strcmp(ps->t[i].text, ")") == 0) {
            depth--;
            if (depth == 0) return arrow_at(ps, i + 1);
        }
    }
    return 0;
}

static int lambda_add_param(AstExpr *e, char *name, AstTypeRef type) {
    int n = e->u.lambda.param_count;
    char **names = realloc(e->u.lambda.param_names, (size_t)(n + 1) * sizeof(*names));
    if (!names) return -1;
    e->u.lambda.param_names = names;
    AstTypeRef *types = realloc(e->u.lambda.param_types,
                                (size_t)(n + 1) * sizeof(*types));
    if (!types) return -1;
    e->u.lambda.param_types = types;
    e->u.lambda.param_names[n] = name;
    e->u.lambda.param_types[n] = type;
    e->u.lambda.param_count = n + 1;
    return 0;
}

/* (x, y) -> expr / x -> { ... }：形参类型可省略，由 sema 按目标接口补全。 */
static AstExpr *parse_lambda(Parser *ps) {
    const Token *start = cur_tok(ps);
    AstExpr *e = new_node(AST_EX_LAMBDA);
    if (!e) { fail(ps, "out of memory"); return NULL; }
    mark_pos(e, start);
    e->u.lambda.iface = ast_ty_builtin(AST_TY_VOID);
    e->u.lambda.ret_type = ast_ty_builtin(AST_TY_VOID);

    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        arrow_at(ps, ps->pos + 1)) {
        char *name = dup_text(ps->t[ps->pos].text);
        if (!name) { fail(ps, "out of memory"); return NULL; }
        if (lambda_add_param(e, name, ast_ty_builtin(AST_TY_VOID)) != 0) {
            free(name);
            fail(ps, "out of memory");
            return NULL;
        }
        ps->pos += 3; /* name - > */
    } else {
        expect(ps, "(");
        while (!ps->failed && !cur_is(ps, ")")) {
            int save = ps->pos;
            AstTypeRef ty = ast_ty_builtin(AST_TY_VOID);
            int typed = 0;
            if (parse_type(ps, &ty)) {
                if (ty.kind != AST_TY_VOID && ps->pos < ps->n &&
                    ps->t[ps->pos].kind == TK_IDENT) {
                    typed = 1;
                } else {
                    ps->pos = save;
                }
            }
            if (!typed) {
                if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                    fail(ps, "expected lambda parameter name");
                    return NULL;
                }
                ty = ast_ty_builtin(AST_TY_VOID);
            }
            char *name = dup_text(ps->t[ps->pos].text);
            if (!name) { fail(ps, "out of memory"); return NULL; }
            ps->pos++;
            if (lambda_add_param(e, name, ty) != 0) {
                free(name);
                fail(ps, "out of memory");
                return NULL;
            }
            if (!accept(ps, ",")) break;
        }
        if (ps->failed) return NULL;
        expect(ps, ")");
        if (!accept(ps, "-") || !accept(ps, ">")) {
            fail(ps, "expected '->' after lambda parameters");
            return NULL;
        }
    }

    if (cur_is(ps, "{")) {
        AstBlock body = parse_block(ps);
        if (ps->failed) {
            free(body.items);
            return NULL;
        }
        e->u.lambda.body_items = body.items;
        e->u.lambda.body_count = body.count;
    } else {
        AstExpr *value = parse_expr(ps);
        if (!value) return NULL;
        AstStmt *ret = calloc(1, sizeof(*ret));
        if (!ret) { fail(ps, "out of memory"); return NULL; }
        ret->kind = AST_ST_RETURN;
        ret->line = value->line;
        ret->col = value->col;
        ret->expr = value;
        e->u.lambda.body_items = ret;
        e->u.lambda.body_count = 1;
    }
    return e;
}

static AstExpr *parse_primary(Parser *ps) {
    if (ps->failed) return NULL;
    if (lambda_ahead(ps)) return parse_lambda(ps);
    const Token *t = cur_tok(ps);
    if (cur_is(ps, "new")) {
        ps->pos++;
        /* new Foo(args)：本编译单元里的类或点分全限定名；new int|String[n]：数组 */
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
            (tok_is(ps, ps->pos + 1, "(") || qualified_call_ahead(ps))) {
            char *cls_name = parse_qualified_name(ps);
            if (!cls_name) { fail(ps, "out of memory"); return NULL; }
            AstExpr *e = new_node(AST_EX_NEW_OBJECT);
            if (!e) { free(cls_name); fail(ps, "out of memory"); return NULL; }
            mark_pos(e, t);
            e->ty = ast_ty_object(cls_name);
            e->u.new_object.cls = cls_name;
            if (parse_arg_list(ps, &e->u.new_object.args,
                               &e->u.new_object.arg_count) != 0) {
                return NULL;
            }
            return e;
        }
        AstTypeRef elem = ast_ty_builtin(AST_TY_VOID);
        if (accept(ps, "int")) elem = ast_ty_builtin(AST_TY_INT);
        else if (accept(ps, "long")) elem = ast_ty_builtin(AST_TY_LONG);
        else if (accept(ps, "float")) elem = ast_ty_builtin(AST_TY_FLOAT);
        else if (accept(ps, "double")) elem = ast_ty_builtin(AST_TY_DOUBLE);
        else if (accept(ps, "byte")) elem = ast_ty_builtin(AST_TY_BYTE);
        else if (accept(ps, "char")) elem = ast_ty_builtin(AST_TY_CHAR);
        else if (accept(ps, "short")) elem = ast_ty_builtin(AST_TY_SHORT);
        else if (accept(ps, "String")) elem = ast_ty_builtin(AST_TY_STRING);
        else if (accept(ps, "Object")) elem = ast_ty_object("java/lang/Object");
        else if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
            const AstClass *cl = ast_find_class(ps->p, ps->t[ps->pos].text);
            if (cl) {
                elem = ast_ty_object(cl->name);
                ps->pos++;
            } else {
                fail(ps, "array element type must be a known type");
                return NULL;
            }
        } else {
            fail(ps, "array element type must be int, long, float, double, byte, char, short, String, Object, or a class");
            return NULL;
        }
        if (!accept(ps, "[")) {
            fail(ps, "expected '[' in array creation");
            return NULL;
        }
        AstExpr *size = parse_expr(ps);
        if (ps->failed) return NULL;
        if (!accept(ps, "]")) {
            fail(ps, "expected ']' after array size");
            return NULL;
        }
        AstExpr *size2 = NULL;
        AstExpr *size3 = NULL;
        int dims = 1;
        if (accept(ps, "[")) {
            dims = 2;
            if (!accept(ps, "]")) {
                size2 = parse_expr(ps);
                if (ps->failed) return NULL;
                if (!accept(ps, "]")) {
                    fail(ps, "expected ']' after array size");
                    return NULL;
                }
            }
            if (accept(ps, "[")) {
                dims = 3;
                if (!accept(ps, "]")) {
                    if (!size2) {
                        fail(ps, "cannot specify array dimension after empty dimension");
                        return NULL;
                    }
                    size3 = parse_expr(ps);
                    if (ps->failed) return NULL;
                    if (!accept(ps, "]")) {
                        fail(ps, "expected ']' after array size");
                        return NULL;
                    }
                }
                if (accept(ps, "[")) {
                    fail(ps, "4D array creation not supported");
                    return NULL;
                }
            }
        }
        AstExpr *e = new_node(AST_EX_NEW_ARRAY);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.new_array.elem_type = elem;
        e->u.new_array.size = size;
        e->u.new_array.size2 = size2;
        e->u.new_array.size3 = size3;
        e->u.new_array.dims = dims;
        return e;
    }
    if (cur_is(ps, "null")) {
        AstExpr *e = new_node(AST_EX_NULL);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, cur_tok(ps));
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_LITERAL &&
        ps->t[ps->pos].text[0] == '\'') {
        AstExpr *e = new_node(AST_EX_CHAR);
        uint16_t char_value = 0;
        if (!e || decode_char_literal(ps->t[ps->pos].text, &char_value) != 0) {
            fail(ps, "invalid char literal");
            return NULL;
        }
        mark_pos(e, &ps->t[ps->pos]);
        e->u.int_value = char_value;
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_LITERAL &&
        ps->t[ps->pos].text[0] == '"') {
        AstExpr *e = new_node(AST_EX_STRING);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, &ps->t[ps->pos]);
        e->u.string = decode_string(ps->t[ps->pos].text);
        if (!e->u.string) { fail(ps, "out of memory"); return NULL; }
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_NUMBER) {
        const char *text = ps->t[ps->pos].text;
        size_t len = strlen(text);
        int is_long = 0;
        int is_float = 0;
        int is_double = 0;
        if (len > 0 && (text[len - 1] == 'f' || text[len - 1] == 'F')) {
            is_float = 1;
            len--;
        } else if (len > 0 && (text[len - 1] == 'd' || text[len - 1] == 'D')) {
            is_double = 1;
            len--;
        } else if (len > 0 && (text[len - 1] == 'L' || text[len - 1] == 'l')) {
            is_long = 1;
            len--;
        } else {
            for (size_t i = 0; i < len; i++) {
                if (text[i] == '.' || text[i] == 'e' || text[i] == 'E') {
                    is_double = 1;
                    break;
                }
            }
        }
        if (len == 0 || len >= 64) {
            fail(ps, (is_float || is_double) ? "invalid floating literal"
                                             : "invalid integer literal");
            return NULL;
        }
        char buf[64];
        memcpy(buf, text, len);
        buf[len] = 0;
        if (is_float) {
            char *endp = NULL;
            float fv = strtof(buf, &endp);
            if (endp == buf || *endp != '\0') {
                fail(ps, "invalid float literal");
                return NULL;
            }
            AstExpr *e = new_node(AST_EX_FLOAT);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, &ps->t[ps->pos]);
            e->u.float_value = fv;
            ps->pos++;
            return e;
        }
        if (is_double) {
            char *endp = NULL;
            double dv = strtod(buf, &endp);
            if (endp == buf || *endp != '\0') {
                fail(ps, "invalid double literal");
                return NULL;
            }
            AstExpr *e = new_node(AST_EX_DOUBLE);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, &ps->t[ps->pos]);
            e->u.double_value = dv;
            ps->pos++;
            return e;
        }
        char *endp = NULL;
        errno = 0;
        long long v = strtoll(buf, &endp, 10);
        if (errno == ERANGE || endp == buf || *endp != '\0') {
            fail(ps, "invalid integer literal");
            return NULL;
        }
        if (is_long) {
            AstExpr *e = new_node(AST_EX_LONG);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, &ps->t[ps->pos]);
            e->u.long_value = (int64_t)v;
            ps->pos++;
            return e;
        }
        if (v < (long long)INT32_MIN || v > (long long)INT32_MAX) {
            fail(ps, "integer literal too large for int; use L suffix for long");
            return NULL;
        }
        AstExpr *e = new_node(AST_EX_INT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, &ps->t[ps->pos]);
        e->u.int_value = (int32_t)v;
        ps->pos++;
        return e;
    }
    if (cur_is(ps, "true") || cur_is(ps, "false")) {
        AstExpr *e = new_node(AST_EX_BOOL);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, cur_tok(ps));
        e->u.int_value = cur_is(ps, "true") ? 1 : 0;
        ps->pos++;
        return e;
    }
    if (cur_is(ps, "super")) {
        /* super.m()/super.f 的接收者：以父类类型看待的 this。
           构造器调用 super(...) 在语句层单独处理，不会走到这里。 */
        if (!tok_is(ps, ps->pos + 1, ".")) {
            fail(ps, "super must be followed by '.'");
            return NULL;
        }
        AstExpr *e = new_node(AST_EX_SUPER);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, cur_tok(ps));
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        const char *name = ps->t[ps->pos].text;
        const Token *id = &ps->t[ps->pos];

        if (tok_is(ps, ps->pos + 1, "(")) {
            ps->pos += 1;                  /* 名字；'(' 留给 parse_arg_list */
            AstExpr *e = new_node(AST_EX_CALL);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, id);
            e->u.call.owner = NULL;
            e->u.call.name = dup_text(name);
            e->u.call.desc = NULL;
            e->u.call.receiver = NULL;
            if (!e->u.call.name) { fail(ps, "out of memory"); return NULL; }
            if (parse_arg_list(ps, &e->u.call.args, &e->u.call.arg_count) != 0) {
                return NULL;
            }
            return e;
        }

        AstExpr *e = new_node(AST_EX_NAME);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, id);
        e->u.name.name = dup_text(name);
        e->u.name.is_field = 0;
        if (!e->u.name.name) { fail(ps, "out of memory"); return NULL; }
        ps->pos++;
        return e;
    }
    fail(ps, "expected expression");
    return NULL;
}

/* 后缀：a[i] 取元素、a.length 取长度，可叠加（a[i] 的结果不能再取下标，
   类型检查留给 codegen） */
static AstExpr *parse_postfix(Parser *ps) {
    AstExpr *e = parse_primary(ps);
    while (!ps->failed && e) {
        if (incdec_pair_at(ps, ps->pos, '+') ||
            incdec_pair_at(ps, ps->pos, '-')) {
            const Token *op_tok = cur_tok(ps);
            int delta = ps->t[ps->pos].text[0] == '+' ? 1 : -1;
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_INCDEC);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            mark_pos(n, op_tok);
            n->u.incdec.operand = e;
            n->u.incdec.delta = delta;
            n->u.incdec.prefix = 0;
            e = n;
            break;
        }
        if (cur_is(ps, ":") && tok_is(ps, ps->pos + 1, ":")) {
            /* Type::m / expr::m / Type::new（JLS 15.13） */
            ps->pos += 2;
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected method name after '::'");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_METHOD_REF);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            if (e->kind == AST_EX_NAME && e->u.name.name) {
                /* 先当作类型名；sema 若发现它是局部/字段，会改按接收者处理 */
                n->u.method_ref.is_type = 1;
                n->u.method_ref.type_name = dup_text(e->u.name.name);
                if (!n->u.method_ref.type_name) {
                    fail(ps, "out of memory");
                    return NULL;
                }
            } else {
                n->u.method_ref.is_type = 0;
                n->u.method_ref.receiver = e;
            }
            n->u.method_ref.name = dup_text(ps->t[ps->pos].text);
            if (!n->u.method_ref.name) { fail(ps, "out of memory"); return NULL; }
            n->u.method_ref.is_ctor =
                strcmp(n->u.method_ref.name, "new") == 0;
            ps->pos++;
            e = n;
        } else if (e->kind == AST_EX_NAME && e->u.name.name &&
                   cur_is(ps, "[") && tok_is(ps, ps->pos + 1, "]")) {
            /* Type[]…[].class 必须先于 a[i]：空括号维是类字面量，不是下标 */
            int dims = 0;
            int save = ps->pos;
            while (cur_is(ps, "[") && tok_is(ps, ps->pos + 1, "]")) {
                ps->pos += 2;
                dims++;
                if (dims > 3) {
                    fail(ps, "4D array class literal not supported");
                    return NULL;
                }
            }
            if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "class") &&
                !tok_is(ps, ps->pos + 2, "(")) {
                const Token *dot = &ps->t[ps->pos];
                ps->pos += 2;
                AstExpr *n = new_node(AST_EX_CLASS_LIT);
                if (!n) { fail(ps, "out of memory"); return NULL; }
                mark_pos(n, dot);
                {
                    size_t len = strlen(e->u.name.name) + (size_t)dims * 2 + 1;
                    char *buf = malloc(len);
                    if (!buf) { fail(ps, "out of memory"); return NULL; }
                    strcpy(buf, e->u.name.name);
                    for (int d = 0; d < dims; d++) strcat(buf, "[]");
                    n->u.class_lit.binary_name = buf;
                }
                n->ty = ast_ty_object("java/lang/Class");
                e = n;
            } else {
                ps->pos = save;
                /* 不是类字面量则走普通 a[i]；下面 accept "[" */
                AstExpr *index = NULL;
                if (!accept(ps, "[")) {
                    fail(ps, "expected '['");
                    return NULL;
                }
                index = parse_expr(ps);
                if (ps->failed) return NULL;
                if (!accept(ps, "]")) {
                    fail(ps, "expected ']'");
                    return NULL;
                }
                AstExpr *n = new_node(AST_EX_ARRAY_LOAD);
                if (!n) { fail(ps, "out of memory"); return NULL; }
                n->line = e->line;
                n->col = e->col;
                n->u.at.array = e;
                n->u.at.index = index;
                e = n;
            }
        } else if (accept(ps, "[")) {
            AstExpr *index = parse_expr(ps);
            if (ps->failed) return NULL;
            if (!accept(ps, "]")) {
                fail(ps, "expected ']'");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_ARRAY_LOAD);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.at.array = e;
            n->u.at.index = index;
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "length") &&
                   !tok_is(ps, ps->pos + 2, "(")) {
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_ARRAY_LENGTH);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.operand = e;
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "super") &&
                   tok_is(ps, ps->pos + 2, ".")) {
            /* I.super.m(...)：显式调用直接父接口的默认方法（JLS 15.12.1）。
               只吃掉「. super」，把最后一个 '.' 留给下一轮，让普通的
               「.name(...)」分支去构造调用——这样 super 只是接收者。 */
            if (e->kind != AST_EX_NAME || !e->u.name.name) {
                fail(ps, "not an enclosing class");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_IFACE_SUPER);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            /* 诊断要指向接口名（javac 也报在 I 上），不是 '.' */
            n->line = e->line;
            n->col = e->col;
            n->u.iface_super = dup_text(e->u.name.name);
            if (!n->u.iface_super) { fail(ps, "out of memory"); return NULL; }
            ps->pos += 2;                  /* '.' 'super' */
            e = n;
        } else if (cur_is(ps, ".") &&
                   ps->pos + 1 < ps->n && ps->t[ps->pos + 1].kind == TK_IDENT &&
                   tok_is(ps, ps->pos + 2, "(")) {
            const char *mname = ps->t[ps->pos + 1].text;
            const Token *dot_id = &ps->t[ps->pos + 1];
            ps->pos += 2;                  /* '.' 与名字；'(' 留给 parse_arg_list */
            AstExpr *n = new_node(AST_EX_CALL);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            mark_pos(n, dot_id);
            n->u.call.receiver = e;
            n->u.call.owner = NULL;
            n->u.call.name = dup_text(mname);
            n->u.call.desc = NULL;
            if (!n->u.call.name) { fail(ps, "out of memory"); return NULL; }
            if (parse_arg_list(ps, &n->u.call.args, &n->u.call.arg_count) != 0) {
                return NULL;
            }
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "class") &&
                   !tok_is(ps, ps->pos + 2, "(")) {
            /* Type.class / int.class / void.class */
            if (e->kind != AST_EX_NAME || !e->u.name.name) {
                fail(ps, "class literal requires a type name");
                return NULL;
            }
            const Token *dot = &ps->t[ps->pos];
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_CLASS_LIT);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            mark_pos(n, dot);
            n->u.class_lit.binary_name = dup_text(e->u.name.name);
            if (!n->u.class_lit.binary_name) {
                fail(ps, "out of memory");
                return NULL;
            }
            n->ty = ast_ty_object("java/lang/Class");
            e = n;
        } else if (cur_is(ps, ".") &&
                   ps->pos + 1 < ps->n && ps->t[ps->pos + 1].kind == TK_IDENT &&
                   !tok_is(ps, ps->pos + 2, "(")) {
            const char *fname = ps->t[ps->pos + 1].text;
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_FIELD);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.field.object = e;
            n->u.field.name = dup_text(fname);
            if (!n->u.field.name) { fail(ps, "out of memory"); return NULL; }
            e = n;
        } else {
            break;
        }
    }
    return e;
}

static AstExpr *parse_unary(Parser *ps) {
    if (ps->failed) return NULL;
    if (lambda_ahead(ps)) return parse_lambda(ps);
    const Token *t = cur_tok(ps);
    if (incdec_pair_at(ps, ps->pos, '+') ||
        incdec_pair_at(ps, ps->pos, '-')) {
        int delta = ps->t[ps->pos].text[0] == '+' ? 1 : -1;
        ps->pos += 2;
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_INCDEC);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.incdec.operand = operand;
        e->u.incdec.delta = delta;
        e->u.incdec.prefix = 1;
        return e;
    }
    if (accept(ps, "-")) {
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_NEG);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "~")) {
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_BITNOT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "!")) {
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_NOT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "+")) return parse_unary(ps);
    if (accept(ps, "(")) {
        /* 基本类型强转：(boolean) / (int) / (long) / (float) / (double) 等 */
        if ((cur_is(ps, "boolean") || cur_is(ps, "byte") ||
             cur_is(ps, "short") || cur_is(ps, "char") ||
             cur_is(ps, "int") || cur_is(ps, "long") ||
             cur_is(ps, "float") || cur_is(ps, "double")) &&
            tok_is(ps, ps->pos + 1, ")")) {
            const char *tname = ps->t[ps->pos].text;
            ps->pos++;
            if (!accept(ps, ")")) {
                fail(ps, "expected ')' after cast type");
                return NULL;
            }
            AstExpr *operand = parse_unary(ps);
            if (!operand) return NULL;
            AstExpr *e = new_node(AST_EX_CAST);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, t);
            e->u.typeop.type_name = dup_text(tname);
            if (!e->u.typeop.type_name) { fail(ps, "out of memory"); return NULL; }
            e->u.typeop.operand = operand;
            return e;
        }
        /* 引用 / 数组强转：(Foo) / (int[]) / (String[][]) */
        {
            int save = ps->pos;
            char *tname = try_parse_typeop_type(ps);
            if (tname && accept(ps, ")")) {
                AstExpr *operand = parse_unary(ps);
                if (!operand) {
                    free(tname);
                    return NULL;
                }
                AstExpr *e = new_node(AST_EX_CAST);
                if (!e) {
                    free(tname);
                    fail(ps, "out of memory");
                    return NULL;
                }
                mark_pos(e, t);
                e->u.typeop.type_name = tname;
                e->u.typeop.operand = operand;
                return e;
            }
            free(tname);
            ps->pos = save;
        }
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return NULL;
        expect(ps, ")");
        return e;
    }
    return parse_postfix(ps);
}

static AstExpr *parse_mul(Parser *ps) {
    AstExpr *e = parse_unary(ps);
    while (!ps->failed) {
        AstBinOp op;
        if (accept(ps, "*")) op = AST_OP_MUL;
        else if (accept(ps, "/")) op = AST_OP_DIV;
        else if (accept(ps, "%")) op = AST_OP_REM;
        else break;
        AstExpr *rhs = parse_unary(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_add(Parser *ps) {
    AstExpr *e = parse_mul(ps);
    while (!ps->failed) {
        AstBinOp op;
        if (accept(ps, "+")) op = AST_OP_ADD;
        else if (accept(ps, "-")) op = AST_OP_SUB;
        else break;
        AstExpr *rhs = parse_mul(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_shift(Parser *ps) {
    AstExpr *e = parse_add(ps);
    while (!ps->failed) {
        AstBinOp op;
        if (accept3(ps, ">", ">", ">")) op = AST_OP_USHR;
        else if (accept2(ps, "<", "<")) op = AST_OP_SHL;
        else if (accept2(ps, ">", ">")) op = AST_OP_SHR;
        else break;
        AstExpr *rhs = parse_add(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_cmp(Parser *ps) {
    AstExpr *e = parse_shift(ps);
    while (!ps->failed) {
        if (cur_is(ps, "instanceof")) {
            const Token *kw = cur_tok(ps);
            ps->pos++;
            char *tname = try_parse_typeop_type(ps);
            if (!tname) {
                fail(ps, "expected type after instanceof");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_INSTANCEOF);
            if (!n) {
                free(tname);
                fail(ps, "out of memory");
                return NULL;
            }
            mark_pos(n, kw);
            n->u.typeop.operand = e;
            n->u.typeop.type_name = tname;
            e = n;
            continue;
        }
        AstCmpOp op;
        if (accept2(ps, "<", "=")) op = AST_CMP_LE;
        else if (accept2(ps, ">", "=")) op = AST_CMP_GE;
        else if (accept2(ps, "=", "=")) op = AST_CMP_EQ;
        else if (accept2(ps, "!", "=")) op = AST_CMP_NE;
        else if (accept(ps, "<")) op = AST_CMP_LT;
        else if (accept(ps, ">")) op = AST_CMP_GT;
        else break;
        AstExpr *rhs = parse_shift(ps);
        if (!rhs) return NULL;
        e = make_cmp(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

/* 单字符 & / |，且不把 && / || 吃掉 */
static int accept_single_amp(Parser *ps) {
    if (!tok_is(ps, ps->pos, "&") || tok_is(ps, ps->pos + 1, "&")) return 0;
    ps->pos++;
    return 1;
}

static int accept_single_bar(Parser *ps) {
    if (!tok_is(ps, ps->pos, "|") || tok_is(ps, ps->pos + 1, "|")) return 0;
    ps->pos++;
    return 1;
}

static AstExpr *parse_bitand(Parser *ps) {
    AstExpr *e = parse_cmp(ps);
    while (!ps->failed) {
        if (!accept_single_amp(ps)) break;
        AstExpr *rhs = parse_cmp(ps);
        if (!rhs) return NULL;
        e = make_bin(AST_OP_AND, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_bitxor(Parser *ps) {
    AstExpr *e = parse_bitand(ps);
    while (!ps->failed) {
        if (!accept(ps, "^")) break;
        AstExpr *rhs = parse_bitand(ps);
        if (!rhs) return NULL;
        e = make_bin(AST_OP_XOR, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_bitor(Parser *ps) {
    AstExpr *e = parse_bitxor(ps);
    while (!ps->failed) {
        if (!accept_single_bar(ps)) break;
        AstExpr *rhs = parse_bitxor(ps);
        if (!rhs) return NULL;
        e = make_bin(AST_OP_OR, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_logic_and(Parser *ps) {
    AstExpr *e = parse_bitor(ps);
    while (!ps->failed) {
        AstLogicOp op;
        if (accept2(ps, "&", "&")) op = AST_LOGI_AND;
        else break;
        AstExpr *rhs = parse_bitor(ps);
        if (!rhs) return NULL;
        AstExpr *n = new_node(AST_EX_LOGIC);
        if (!n) { fail(ps, "out of memory"); return NULL; }
        if (e) {
            n->line = e->line;
            n->col = e->col;
        }
        n->u.logic.op = op;
        n->u.logic.lhs = e;
        n->u.logic.rhs = rhs;
        e = n;
    }
    return e;
}

static AstExpr *parse_logic_or(Parser *ps) {
    AstExpr *e = parse_logic_and(ps);
    while (!ps->failed) {
        AstLogicOp op;
        if (accept2(ps, "|", "|")) op = AST_LOGI_OR;
        else break;
        AstExpr *rhs = parse_logic_and(ps);
        if (!rhs) return NULL;
        AstExpr *n = new_node(AST_EX_LOGIC);
        if (!n) { fail(ps, "out of memory"); return NULL; }
        if (e) {
            n->line = e->line;
            n->col = e->col;
        }
        n->u.logic.op = op;
        n->u.logic.lhs = e;
        n->u.logic.rhs = rhs;
        e = n;
    }
    return e;
}

static AstExpr *parse_conditional(Parser *ps) {
    AstExpr *cond = parse_logic_or(ps);
    if (!cond || !cur_is(ps, "?")) return cond;

    const Token *q = cur_tok(ps);
    ps->pos++; /* '?' */
    AstExpr *then_expr = parse_expr(ps);
    if (!then_expr) return NULL;
    if (!accept(ps, ":")) {
        fail(ps, "expected ':' in conditional expression");
        return NULL;
    }
    AstExpr *else_expr = parse_conditional(ps);
    if (!else_expr) return NULL;

    AstExpr *e = new_node(AST_EX_COND);
    if (!e) {
        fail(ps, "out of memory");
        return NULL;
    }
    e->line = q->line;
    e->col = q->col;
    e->u.cond.cond = cond;
    e->u.cond.then_expr = then_expr;
    e->u.cond.else_expr = else_expr;
    return e;
}

static AstExpr *parse_expr(Parser *ps) {
    return parse_conditional(ps);
}

/* System.out/err.print/println(...)：csgc 的语法糖，产出的字节码是标准的
   getstatic + invokevirtual（与 javac 一致），VM 侧没有特判。 */
static int at_println(Parser *ps) {
    if (!tok_is(ps, ps->pos, "System") || !tok_is(ps, ps->pos + 1, ".")) return 0;
    if (!tok_is(ps, ps->pos + 2, "out") && !tok_is(ps, ps->pos + 2, "err")) return 0;
    if (!tok_is(ps, ps->pos + 3, ".")) return 0;
    if (!tok_is(ps, ps->pos + 4, "println") && !tok_is(ps, ps->pos + 4, "print")) return 0;
    return tok_is(ps, ps->pos + 5, "(");
}

/* pos 处是否是局部变量声明的类型开头（基本类型 / 已知引用类型）。
   与 parse_stmt 里的声明判定同一套规则，供可选的 final 前缀预读。 */
static int local_type_ahead(Parser *ps, int pos) {
    if (tok_is(ps, pos, "int") || tok_is(ps, pos, "long") ||
        tok_is(ps, pos, "float") || tok_is(ps, pos, "double") ||
        tok_is(ps, pos, "boolean") || tok_is(ps, pos, "String") ||
        tok_is(ps, pos, "Object") || tok_is(ps, pos, "byte") ||
        tok_is(ps, pos, "char") || tok_is(ps, pos, "short"))
        return 1;
    if (pos + 1 < ps->n && ps->t[pos].kind == TK_IDENT &&
        (ps->t[pos + 1].kind == TK_IDENT ||
         (tok_is(ps, pos + 1, "[") && ast_find_class(ps->p, ps->t[pos].text))))
        return 1;
    return 0;
}

/* 单语句体：if/while/for/do 的控制体既可以是块，也可以是单条语句或空语句。
   块形式保持原有作用域；单语句包装成只含一项的块，空语句包装为空块。 */
static AstBlock parse_body_block(Parser *ps) {
    AstBlock b;
    b.items = NULL;
    b.count = 0;
    if (cur_is(ps, "{")) return parse_block(ps);
    if (accept(ps, ";")) return b;
    b.items = calloc(1, sizeof(AstStmt));
    if (!b.items) {
        fail(ps, "out of memory");
        return b;
    }
    parse_stmt(ps, &b.items[0]);
    if (ps->failed) return b;
    b.count = 1;
    return b;
}

static void parse_stmt(Parser *ps, AstStmt *out) {
    memset(out, 0, sizeof(*out));
    const Token *t = cur_tok(ps);
    out->line = t->line;
    out->col = t->col;

    if (t->kind == TK_EOF) {
        fail(ps, "unexpected end of file");
        return;
    }
    if (cur_is(ps, "}")) {
        fail(ps, "unexpected '}'");
        return;
    }
    if (cur_is(ps, "{")) {
        out->kind = AST_ST_BLOCK;
        out->then_block = parse_block(ps);
        return;
    }

    /* 标签语句：IDENT ':' statement */
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, ":")) {
        const char *lname = ps->t[ps->pos].text;
        ps->pos += 2;
        AstStmt *child = calloc(1, sizeof(AstStmt));
        if (!child) {
            fail(ps, "out of memory");
            return;
        }
        if (accept(ps, ";")) {
            child->kind = AST_ST_BLOCK;
            child->line = t->line;
            child->col = t->col;
        } else {
            parse_stmt(ps, child);
            if (ps->failed) {
                free(child->name);
                free(child);
                return;
            }
        }
        out->kind = AST_ST_LABEL;
        out->label = dup_text(lname);
        out->labeled_stmt = child;
        if (!out->label) fail(ps, "out of memory");
        return;
    }

    if (at_println(ps)) {
        int is_err = tok_is(ps, ps->pos + 2, "err");
        int no_nl = tok_is(ps, ps->pos + 4, "print");
        ps->pos += 6;
        AstExpr *e = NULL;
        if (!tok_is(ps, ps->pos, ")")) e = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        accept(ps, ";");
        out->kind = AST_ST_PRINT;
        out->print_err = is_err;
        out->print_no_newline = no_nl;
        out->expr = e;
        return;
    }

    /* 显式构造器调用 super(...) / this(...)。JLS 8.8.7.1 要求它必须是
       构造器的第一条语句，位置合法性由 sema 检查（这里只做语法）。 */
    if ((cur_is(ps, "super") || cur_is(ps, "this")) && tok_is(ps, ps->pos + 1, "(")) {
        int is_super = cur_is(ps, "super");
        ps->pos++;
        out->kind = AST_ST_CTOR_CALL;
        out->is_super = is_super;
        if (parse_arg_list(ps, &out->args, &out->arg_count) != 0) return;
        accept(ps, ";");
        return;
    }

    if (cur_is(ps, "return")) {
        ps->pos++;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_RETURN;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "break")) {
        ps->pos++;
        out->kind = AST_ST_BREAK;
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
            out->label = dup_text(ps->t[ps->pos].text);
            if (!out->label) { fail(ps, "out of memory"); return; }
            ps->pos++;
        }
        if (!accept(ps, ";")) { fail(ps, "expected ';' after break"); return; }
        return;
    }

    if (cur_is(ps, "continue")) {
        ps->pos++;
        out->kind = AST_ST_CONTINUE;
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
            out->label = dup_text(ps->t[ps->pos].text);
            if (!out->label) { fail(ps, "out of memory"); return; }
            ps->pos++;
        }
        if (!accept(ps, ";")) { fail(ps, "expected ';' after continue"); return; }
        return;
    }

    if (cur_is(ps, "switch")) {
        parse_switch(ps, out);
        return;
    }

    if (cur_is(ps, "if")) {
        ps->pos++;
        expect(ps, "(");
        AstExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = AST_ST_IF;
        out->expr = cond;
        out->then_block = parse_body_block(ps);
        if (ps->failed) return;
        if (accept(ps, "else")) {
            out->else_block = parse_body_block(ps);
            if (ps->failed) return;
        }
        return;
    }

    if (cur_is(ps, "throw")) {
        ps->pos++;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_THROW;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "try")) {
        ps->pos++;
        out->kind = AST_ST_TRY;
        if (cur_is(ps, "(")) {
            ps->pos++;
            int rcap = 4;
            while (!cur_is(ps, ")") && !ps->failed) {
                AstResource r;
                memset(&r, 0, sizeof(r));
                const Token *rt = cur_tok(ps);
                r.line = rt->line;
                r.col = rt->col;
                /* Java 9 资源变量形式 try (r)：单个标识符后接 ')' 或 ';' */
                if (rt->kind == TK_IDENT && ps->pos + 1 < ps->n &&
                    (tok_is(ps, ps->pos + 1, ")") || tok_is(ps, ps->pos + 1, ";"))) {
                    r.is_var_ref = 1;
                    r.var_name = dup_text(rt->text);
                    ps->pos++;
                } else {
                    if (cur_is(ps, "final")) ps->pos++;
                    AstTypeRef rty;
                    if (!parse_type(ps, &rty)) {
                        fail(ps, "expected resource type");
                        break;
                    }
                    r.type = rty;
                    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                        fail(ps, "expected resource variable name");
                        break;
                    }
                    r.var_name = dup_text(ps->t[ps->pos].text);
                    ps->pos++;
                    if (!accept(ps, "=")) {
                        fail(ps, "expected '=' in resource declaration");
                        break;
                    }
                    r.init = parse_expr(ps);
                    if (ps->failed) break;
                }
                if (!r.var_name) {
                    fail(ps, "out of memory");
                    break;
                }
                if (!out->resources || out->resource_count >= rcap) {
                    rcap *= 2;
                    AstResource *tmp = realloc(out->resources,
                                               (size_t)rcap * sizeof(AstResource));
                    if (!tmp) {
                        fail(ps, "out of memory");
                        break;
                    }
                    out->resources = tmp;
                }
                out->resources[out->resource_count++] = r;
                if (accept(ps, ";")) continue;
                break;
            }
            if (ps->failed) return;
            if (!accept(ps, ")")) {
                fail(ps, "expected ')' after try-with-resources");
                return;
            }
        }
        out->try_block = parse_block(ps);
        if (ps->failed) return;
        int cap = 4;
        int n = 0;
        AstCatch *catches = calloc((size_t)cap, sizeof(AstCatch));
        if (!catches) {
            fail(ps, "out of memory");
            return;
        }
        while (accept(ps, "catch")) {
            expect(ps, "(");
            char **ctypes = NULL;
            int ctype_count = 0;
            for (;;) {
                char *ctq = parse_qualified_name(ps);
                if (!ctq) {
                    fail(ps, "expected exception type in catch");
                    for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                    free(ctypes);
                    free(catches);
                    return;
                }
                char **ctmp = realloc(ctypes,
                                      (size_t)(ctype_count + 1) * sizeof(char *));
                if (!ctmp) {
                    free(ctq);
                    fail(ps, "out of memory");
                    for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                    free(ctypes);
                    free(catches);
                    return;
                }
                ctypes = ctmp;
                ctypes[ctype_count] = ctq;
                ctype_count++;
                if (accept(ps, "|")) continue;
                break;
            }
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected catch variable name");
                for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                free(ctypes);
                free(catches);
                return;
            }
            const char *vname = ps->t[ps->pos].text;
            int cline = ps->t[ps->pos].line;
            int ccol = ps->t[ps->pos].col;
            ps->pos++;
            expect(ps, ")");
            if (n >= cap) {
                cap *= 2;
                AstCatch *tmp = realloc(catches, (size_t)cap * sizeof(AstCatch));
                if (!tmp) {
                    fail(ps, "out of memory");
                    for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                    free(ctypes);
                    free(catches);
                    return;
                }
                catches = tmp;
            }
            memset(&catches[n], 0, sizeof(AstCatch));
            catches[n].type_names = ctypes;
            catches[n].type_count = ctype_count;
            catches[n].var_name = dup_text(vname);
            catches[n].line = cline;
            catches[n].col = ccol;
            catches[n].body = parse_block(ps);
            if (ps->failed || !catches[n].var_name) {
                for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                free(ctypes);
                free(catches);
                return;
            }
            n++;
        }
        out->has_finally = 0;
        if (accept(ps, "finally")) {
            out->finally_block = parse_block(ps);
            if (ps->failed) {
                free(catches);
                return;
            }
            out->has_finally = 1;
        }
        if (n == 0 && !out->has_finally && out->resource_count == 0) {
            fail(ps, "try requires catch or finally");
            free(catches);
            return;
        }
        if (n == 0) {
            free(catches);
            out->catches = NULL;
            out->catch_count = 0;
        } else {
            out->catches = catches;
            out->catch_count = n;
        }
        return;
    }

    if (cur_is(ps, "while")) {
        ps->pos++;
        expect(ps, "(");
        AstExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = AST_ST_WHILE;
        out->expr = cond;
        out->then_block = parse_body_block(ps);
        return;
    }

    if (cur_is(ps, "do")) {
        ps->pos++;
        out->kind = AST_ST_DO;
        out->then_block = parse_body_block(ps);
        if (ps->failed) return;
        if (!accept(ps, "while")) {
            fail(ps, "expected 'while' after do body");
            return;
        }
        expect(ps, "(");
        out->expr = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        if (!accept(ps, ";")) {
            fail(ps, "expected ';' after do-while");
            return;
        }
        return;
    }

    if (cur_is(ps, "for")) {
        parse_for(ps, out);
        return;
    }

    /* synchronized (expr) { ... } */
    if (cur_is(ps, "synchronized")) {
        ps->pos++;
        expect(ps, "(");
        AstExpr *lock = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = AST_ST_SYNC;
        out->expr = lock;
        out->then_block = parse_block(ps);
        return;
    }

    /* assert expr; → if (!expr) throw new AssertionError();（始终检查，无 -ea） */
    if (cur_is(ps, "assert")) {
        const Token *at = cur_tok(ps);
        ps->pos++;
        AstExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        AstExpr *notc = new_node(AST_EX_NOT);
        if (!notc) { fail(ps, "out of memory"); return; }
        notc->line = at->line;
        notc->col = at->col;
        notc->u.operand = cond;

        AstExpr *ne = new_node(AST_EX_NEW_OBJECT);
        if (!ne) { fail(ps, "out of memory"); return; }
        ne->line = at->line;
        ne->col = at->col;
        ne->u.new_object.cls = dup_text("AssertionError");
        ne->u.new_object.desc = NULL;
        ne->u.new_object.args = NULL;
        ne->u.new_object.arg_count = 0;
        if (!ne->u.new_object.cls) { fail(ps, "out of memory"); return; }

        AstStmt *th = calloc(1, sizeof(AstStmt));
        if (!th) { fail(ps, "out of memory"); return; }
        th->kind = AST_ST_THROW;
        th->line = at->line;
        th->col = at->col;
        th->expr = ne;

        out->kind = AST_ST_IF;
        out->expr = notc;
        out->then_block.items = th;
        out->then_block.count = 1;
        return;
    }

    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        (tok_is(ps, ps->pos + 1, "(") ||
         (tok_is(ps, ps->pos + 1, ".") &&
          ps->pos + 2 < ps->n && ps->t[ps->pos + 2].kind == TK_IDENT &&
          tok_is(ps, ps->pos + 3, "(")))) {
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_EXPR;
        out->expr = e;
        return;
    }

    if (incdec_stmt_ahead(ps)) {
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_EXPR;
        out->expr = e;
        return;
    }

    /* 局部声明：可选 final，基本类型 / String / Object / 本单元类，以及数组 */
    int local_is_final = 0;
    if (cur_is(ps, "final") && local_type_ahead(ps, ps->pos + 1)) {
        ps->pos++;
        local_is_final = 1;
    }
    if (local_type_ahead(ps, ps->pos)) {
        AstTypeRef type;
        if (!parse_type(ps, &type)) {
            fail(ps, "expected variable type");
            return;
        }
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected variable name");
            return;
        }
        const char *name = ps->t[ps->pos].text;
        ps->pos++;
        if (!accept(ps, "=")) {
            fail(ps, "expected '=' in declaration");
            return;
        }
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_DECL;
        out->type = type;
        out->is_final = local_is_final;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = e;
        return;
    }

    /* a.f = v / a.b.f = v / obj.field op= v。
       支持嵌套字段接收者；最后一个点后的标识符是被写字段。 */
    AstBinOp field_cop = AST_OP_ADD;
    int field_compound = 0;
    int field_rhs_pos = -1;
    int field_final_token = -1;
    int field_start_token = ps->pos;
    if (ps->pos + 2 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, ".")) {
        int scan = ps->pos + 1;
        while (scan + 1 < ps->n && tok_is(ps, scan, ".") &&
               ps->t[scan + 1].kind == TK_IDENT) {
            field_final_token = scan + 1;
            scan += 2;
        }
        if (field_final_token >= 0 && scan < ps->n) {
            if (tok_is(ps, scan, "=")) {
                field_rhs_pos = scan + 1;
            } else {
                int eq_pos = -1;
                field_compound =
                    compound_op_at(ps, scan, &field_cop, &eq_pos);
                if (field_compound) field_rhs_pos = eq_pos + 1;
            }
        }
    }
    if (field_rhs_pos >= 0) {
        const char *obj_name = ps->t[ps->pos].text;
        const char *fname = ps->t[field_final_token].text;
        int line = ps->t[ps->pos].line;
        int col = ps->t[ps->pos].col;
        ps->pos = field_rhs_pos;
        AstExpr *value = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");

        /* super.x = v 的接收者是「以父类类型看待的 this」，不是变量名 */
        AstExpr *obj = strcmp(obj_name, "super") == 0 ? new_node(AST_EX_SUPER)
                                                     : new_node(AST_EX_NAME);
        if (!obj) { fail(ps, "out of memory"); return; }
        obj->line = line;
        obj->col = col;
        if (obj->kind == AST_EX_NAME) {
            obj->u.name.name = dup_text(obj_name);
            obj->u.name.is_field = 0;
            if (!obj->u.name.name) { fail(ps, "out of memory"); return; }
        }

        /* 构造 a.b.c 中除最后字段 c 外的接收者链 a.b。 */
        for (int field_token = field_start_token + 2;
             field_token < field_final_token;
             field_token += 2) {
            AstExpr *link = new_node(AST_EX_FIELD);
            if (!link) { fail(ps, "out of memory"); return; }
            link->line = ps->t[field_token].line;
            link->col = ps->t[field_token].col;
            link->u.field.object = obj;
            link->u.field.name = dup_text(ps->t[field_token].text);
            if (!link->u.field.name) { fail(ps, "out of memory"); return; }
            obj = link;
        }

        out->kind = AST_ST_FIELD_STORE;
        out->object = obj;
        out->name = dup_text(fname);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = value;
        out->is_compound = field_compound;
        out->compound_op = field_cop;
        return;
    }

    /* a[i] = v 或 a[i][j] = v：语法上保留名字，类型与 slot 交给 Lower */
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "[")) {
        const char *name = ps->t[ps->pos].text;
        ps->pos += 2;              /* 标识符 + '[' */
        AstExpr *index = parse_expr(ps);
        if (ps->failed) return;
        if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
        AstExpr *index2 = NULL;
        AstExpr *index3 = NULL;
        if (accept(ps, "[")) {
            index2 = parse_expr(ps);
            if (ps->failed) return;
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
            if (accept(ps, "[")) {
                index3 = parse_expr(ps);
                if (ps->failed) return;
                if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
            }
        }
        AstBinOp arr_cop = AST_OP_ADD;
        int arr_eq = -1;
        int arr_compound = compound_op_at(ps, ps->pos, &arr_cop, &arr_eq);
        if (accept(ps, "=")) {
            arr_compound = 0;
        } else if (arr_compound) {
            ps->pos = arr_eq + 1;
        } else {
            fail(ps, "expected '=' in array assignment");
            return;
        }
        AstExpr *value = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");

        out->kind = AST_ST_ARRAY_STORE;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->index = index;
        out->index2 = index2;
        out->index3 = index3;
        out->expr = value;
        out->is_compound = arr_compound;
        out->compound_op = arr_cop;
        return;
    }

    AstBinOp local_cop = AST_OP_ADD;
    int local_eq = -1;
    int local_compound =
        ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        compound_op_at(ps, ps->pos + 1, &local_cop, &local_eq);
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        (tok_is(ps, ps->pos + 1, "=") || local_compound)) {
        const char *name = ps->t[ps->pos].text;
        ps->pos = local_compound ? local_eq + 1 : ps->pos + 2;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_ASSIGN;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = e;
        out->is_compound = local_compound;
        out->compound_op = local_cop;
        return;
    }

    {
        char msg[96];
        const Token *cur = cur_tok(ps);
        if (cur->kind == TK_IDENT || cur->kind == TK_NUMBER)
            snprintf(msg, sizeof(msg), "unsupported statement near '%s'", cur->text);
        else
            snprintf(msg, sizeof(msg), "unsupported statement near '%s'",
                     cur->text[0] ? cur->text : lex_kind_name(cur->kind));
        fail(ps, msg);
    }
}

/* for-each 合成名计数，保证同方法内不撞名 */
static int g_foreach_id;

/* 把 for (Type x : arr) body 脱糖成索引 for */
static int parse_foreach(Parser *ps, AstStmt *out, AstTypeRef elem_ty,
                         const char *var_name, const Token *var_tok) {
    AstExpr *arr = parse_expr(ps);
    if (ps->failed || !arr) return -1;
    expect(ps, ")");
    AstBlock user = parse_body_block(ps);
    if (ps->failed) return -1;

    char iname[32], aname[32];
    int id = g_foreach_id++;
    snprintf(iname, sizeof(iname), "$fe_i%d", id);
    snprintf(aname, sizeof(aname), "$fe_a%d", id);

    /* { ArrTy $a = arr; for (int $i=0; $i < $a.length; $i=$i+1) { T x=$a[$i]; body } } */
    AstStmt *items = calloc(2, sizeof(AstStmt));
    if (!items) { fail(ps, "out of memory"); return -1; }

    /* 数组临时：类型在 sema 用右值类型；这里先记 OBJECT 占位，DECL 用 VOID 会失败——
       用与元素相关的数组类型不可靠，改用「不写死」：声明为与 arr 同型靠 sema。
       教学简化：要求循环变量类型已知，数组临时用循环变量类型的一维数组描述困难，
       故直接用 for 三次访问 arr（副作用数组表达式教学上少见）。 */
    free(items);

    AstStmt *init = calloc(1, sizeof(AstStmt));
    AstStmt *update = calloc(1, sizeof(AstStmt));
    if (!init || !update) {
        free(init); free(update);
        fail(ps, "out of memory");
        return -1;
    }
    init->kind = AST_ST_DECL;
    init->line = var_tok->line;
    init->col = var_tok->col;
    init->type = ast_ty_builtin(AST_TY_INT);
    init->name = dup_text(iname);
    {
        AstExpr *z = new_node(AST_EX_INT);
        if (!z || !init->name) { fail(ps, "out of memory"); return -1; }
        z->line = var_tok->line; z->col = var_tok->col;
        z->u.int_value = 0;
        init->expr = z;
    }

    AstExpr *idx_name = new_node(AST_EX_NAME);
    AstExpr *arr_len_base = new_node(AST_EX_NAME);
    /* 条件用副本：length 与下标各需一份 arr 树——简单名则复制名字；否则只允许简单名 arr */
    if (arr->kind != AST_EX_NAME) {
        fail_at(ps, arr->line, arr->col, "for-each array expression must be a variable");
        return -1;
    }
    if (!idx_name || !arr_len_base) { fail(ps, "out of memory"); return -1; }
    idx_name->line = var_tok->line; idx_name->col = var_tok->col;
    idx_name->u.name.name = dup_text(iname);
    idx_name->u.name.is_field = 0;
    arr_len_base->line = arr->line; arr_len_base->col = arr->col;
    arr_len_base->u.name.name = dup_text(arr->u.name.name);
    arr_len_base->u.name.is_field = 0;

    AstExpr *len = new_node(AST_EX_ARRAY_LENGTH);
    if (!len || !idx_name->u.name.name || !arr_len_base->u.name.name) {
        fail(ps, "out of memory");
        return -1;
    }
    len->line = arr->line; len->col = arr->col;
    len->u.operand = arr_len_base;

    AstExpr *cond = new_node(AST_EX_CMP);
    if (!cond) { fail(ps, "out of memory"); return -1; }
    cond->line = var_tok->line; cond->col = var_tok->col;
    cond->u.cmp.op = AST_CMP_LT;
    cond->u.cmp.lhs = idx_name;
    cond->u.cmp.rhs = len;
    cond->u.cmp.is_ref = 0;

    /* update: $i = $i + 1 */
    {
        AstExpr *lhs = new_node(AST_EX_NAME);
        AstExpr *one = new_node(AST_EX_INT);
        AstExpr *add = new_node(AST_EX_BIN);
        if (!lhs || !one || !add) { fail(ps, "out of memory"); return -1; }
        lhs->line = var_tok->line; lhs->col = var_tok->col;
        lhs->u.name.name = dup_text(iname);
        lhs->u.name.is_field = 0;
        one->u.int_value = 1;
        one->line = var_tok->line; one->col = var_tok->col;
        add->line = var_tok->line; add->col = var_tok->col;
        add->u.bin.op = AST_OP_ADD;
        add->u.bin.lhs = lhs;
        add->u.bin.rhs = one;
        update->kind = AST_ST_ASSIGN;
        update->line = var_tok->line;
        update->col = var_tok->col;
        update->name = dup_text(iname);
        update->expr = add;
        if (!update->name || !lhs->u.name.name) { fail(ps, "out of memory"); return -1; }
    }

    AstStmt *decl = calloc(1, sizeof(AstStmt));
    if (!decl) { fail(ps, "out of memory"); return -1; }
    decl->kind = AST_ST_DECL;
    decl->line = var_tok->line;
    decl->col = var_tok->col;
    decl->type = elem_ty;
    decl->name = dup_text(var_name);
    {
        AstExpr *abase = new_node(AST_EX_NAME);
        AstExpr *iuse = new_node(AST_EX_NAME);
        AstExpr *load = new_node(AST_EX_ARRAY_LOAD);
        if (!abase || !iuse || !load || !decl->name) {
            fail(ps, "out of memory");
            return -1;
        }
        abase->u.name.name = dup_text(arr->u.name.name);
        abase->u.name.is_field = 0;
        abase->line = arr->line; abase->col = arr->col;
        iuse->u.name.name = dup_text(iname);
        iuse->u.name.is_field = 0;
        iuse->line = var_tok->line; iuse->col = var_tok->col;
        load->line = var_tok->line; load->col = var_tok->col;
        load->u.at.array = abase;
        load->u.at.index = iuse;
        decl->expr = load;
        if (!abase->u.name.name || !iuse->u.name.name) {
            fail(ps, "out of memory");
            return -1;
        }
    }

    AstStmt *body_items = calloc((size_t)(user.count + 1), sizeof(AstStmt));
    if (!body_items) { fail(ps, "out of memory"); return -1; }
    body_items[0] = *decl;
    free(decl);
    for (int i = 0; i < user.count; i++) body_items[i + 1] = user.items[i];
    free(user.items);

    out->kind = AST_ST_FOR;
    out->for_init = init;
    out->for_cond = cond;
    out->for_update = update;
    out->for_body.items = body_items;
    out->for_body.count = user.count + 1;
    /* arr 由 ast_alloc_expr 登记，勿手动 free；未挂入树的节点由 ast_free 统一回收 */
    (void)arr;
    return 0;
}

static void parse_for(Parser *ps, AstStmt *out) {
    ps->pos++;                 /* for */
    expect(ps, "(");
    if (ps->failed) return;

    /* for (Type x : arr) — 增强 for，仅数组 */
    {
        int save = ps->pos;
        AstTypeRef ety;
        if (parse_type(ps, &ety) && ps->pos < ps->n &&
            ps->t[ps->pos].kind == TK_IDENT) {
            const Token *vtok = &ps->t[ps->pos];
            const char *vname = vtok->text;
            ps->pos++;
            if (accept(ps, ":")) {
                if (parse_foreach(ps, out, ety, vname, vtok) != 0) return;
                return;
            }
        }
        ps->pos = save;
    }

    AstStmt *init = NULL;
    if (!cur_is(ps, ";")) {
        init = calloc(1, sizeof(AstStmt));
        if (!init) { fail(ps, "out of memory"); return; }
        parse_stmt(ps, init);
        if (ps->failed) {
            free(init->name);
            free(init);
            return;
        }
    } else {
        ps->pos++;
    }

    AstExpr *cond = NULL;
    if (!cur_is(ps, ";")) {
        cond = parse_expr(ps);
        if (ps->failed) {
            if (init) {
                free(init->name);
                free(init);
            }
            return;
        }
    }
    expect(ps, ";");

    AstStmt *update = NULL;
    if (!cur_is(ps, ")")) {
        update = calloc(1, sizeof(AstStmt));
        if (!update) {
            fail(ps, "out of memory");
            if (init) {
                free(init->name);
                free(init);
            }
            return;
        }
        /* 更新表达式只能是赋值或调用，复用 parse_stmt */
        parse_stmt(ps, update);
        if (ps->failed) {
            free(update->name);
            free(update);
            if (init) {
                free(init->name);
                free(init);
            }
            return;
        }
    }
    expect(ps, ")");

    AstBlock body = parse_body_block(ps);
    if (ps->failed) {
        if (init) {
            free(init->name);
            free(init);
        }
        if (update) {
            free(update->name);
            free(update);
        }
        free(body.items);
        return;
    }

    out->kind = AST_ST_FOR;
    out->for_init = init;
    out->for_cond = cond;
    out->for_update = update;
    out->for_body = body;
}

/* switch 块内语句：直到下一个 case/default/} */
static AstBlock parse_switch_body(Parser *ps) {
    AstBlock b;
    b.items = NULL;
    b.count = 0;
    int cap = 0;

    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        if (cur_is(ps, "case") || cur_is(ps, "default")) break;
        if (accept(ps, ";")) continue;
        int before = ps->pos;
        AstStmt s;
        parse_stmt(ps, &s);
        if (ps->failed) break;
        if (ps->pos == before) {
            fail(ps, "unexpected token");
            break;
        }
        if (b.count >= cap) {
            cap = cap ? cap * 2 : 4;
            AstStmt *tmp = realloc(b.items, (size_t)cap * sizeof(AstStmt));
            if (!tmp) {
                fail(ps, "out of memory");
                break;
            }
            b.items = tmp;
        }
        b.items[b.count++] = s;
    }
    return b;
}

static void parse_switch(Parser *ps, AstStmt *out) {
    ps->pos++;
    expect(ps, "(");
    AstExpr *sel = parse_expr(ps);
    if (ps->failed) return;
    expect(ps, ")");
    expect(ps, "{");
    out->kind = AST_ST_SWITCH;
    out->expr = sel;
    out->cases = NULL;
    out->case_count = 0;
    int cap = 0;
    int seen_default = 0;

    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        const Token *t = cur_tok(ps);
        if (!cur_is(ps, "case") && !cur_is(ps, "default")) {
            fail(ps, "expected case or default in switch");
            return;
        }
        if (out->case_count >= cap) {
            cap = cap ? cap * 2 : 8;
            AstSwitchCase *tmp = realloc(out->cases, (size_t)cap * sizeof(AstSwitchCase));
            if (!tmp) {
                fail(ps, "out of memory");
                return;
            }
            out->cases = tmp;
        }
        AstSwitchCase *c = &out->cases[out->case_count];
        memset(c, 0, sizeof(*c));
        c->line = t->line;
        c->col = t->col;

        if (cur_is(ps, "default")) {
            if (seen_default) {
                fail(ps, "duplicate default label in switch");
                return;
            }
            seen_default = 1;
            ps->pos++;
            c->is_default = 1;
            expect(ps, ":");
            c->body = parse_switch_body(ps);
            out->case_count++;
            continue;
        }
        ps->pos++; /* case */
        c->label = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ":");
        c->body = parse_switch_body(ps);
        out->case_count++;
    }
    expect(ps, "}");
}

static AstBlock parse_block(Parser *ps) {
    AstBlock b;
    b.items = NULL;
    b.count = 0;
    int cap = 0;

    if (!accept(ps, "{")) {
        fail(ps, "expected '{'");
        return b;
    }

    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        if (accept(ps, ";")) continue;
        int before = ps->pos;
        AstStmt s;
        parse_stmt(ps, &s);
        if (ps->failed) break;
        if (ps->pos == before) {
            fail(ps, "unexpected token");
            break;
        }
        if (b.count >= cap) {
            cap = cap ? cap * 2 : 8;
            AstStmt *tmp = realloc(b.items, (size_t)cap * sizeof(AstStmt));
            if (!tmp) {
                fail(ps, "out of memory");
                break;
            }
            b.items = tmp;
        }
        b.items[b.count++] = s;
    }
    expect(ps, "}");
    return b;
}

/* 跳过修饰符；把 static/abstract/default/final 与访问修饰符都记下来。
   abstract 与 default 只对方法有意义（JLS 8.4.3 / 9.4）。 */
static int parse_modifiers(Parser *ps, int *saw_static, int *access,
                           int *saw_abstract, int *saw_default,
                           int *saw_final, int *saw_synchronized,
                           int *saw_native) {
    int any = 0;
    if (saw_static) *saw_static = 0;
    if (access) *access = AST_ACCESS_PACKAGE;
    if (saw_abstract) *saw_abstract = 0;
    if (saw_default) *saw_default = 0;
    if (saw_final) *saw_final = 0;
    if (saw_synchronized) *saw_synchronized = 0;
    if (saw_native) *saw_native = 0;
    while (cur_is(ps, "public") || cur_is(ps, "private") ||
           cur_is(ps, "protected") || cur_is(ps, "static") ||
           cur_is(ps, "final") || cur_is(ps, "abstract") ||
           cur_is(ps, "default") || cur_is(ps, "synchronized") ||
           cur_is(ps, "native")) {
        if (cur_is(ps, "static")) {
            if (saw_static) *saw_static = 1;
        } else if (cur_is(ps, "abstract")) {
            if (saw_abstract) *saw_abstract = 1;
        } else if (cur_is(ps, "default")) {
            if (saw_default) *saw_default = 1;
        } else if (cur_is(ps, "final")) {
            if (saw_final) *saw_final = 1;
        } else if (cur_is(ps, "synchronized")) {
            if (saw_synchronized) *saw_synchronized = 1;
        } else if (cur_is(ps, "native")) {
            if (saw_native) *saw_native = 1;
        } else if (access) {
            if (cur_is(ps, "public")) *access = AST_ACCESS_PUBLIC;
            else if (cur_is(ps, "private")) *access = AST_ACCESS_PRIVATE;
            else if (cur_is(ps, "protected")) *access = AST_ACCESS_PROTECTED;
        }
        ps->pos++;
        any = 1;
    }
    return any;
}

/* 已吃掉首个 '['：解析 ] 以及可选的第二/第三层 []（四维拒绝） */
static int finish_array_dims(Parser *ps, AstTypeRef *out, AstType one, AstType two,
                             AstType three) {
    if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
    if (accept(ps, "[")) {
        if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
        if (accept(ps, "[")) {
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
            if (accept(ps, "[")) {
                fail(ps, "4D array type not supported");
                return 0;
            }
            *out = ast_ty_builtin(three);
        } else {
            *out = ast_ty_builtin(two);
        }
    } else {
        *out = ast_ty_builtin(one);
    }
    return 1;
}

/* 引用类型数组：组件类二进制名 + [] / [][] / [][][] */
static int finish_ref_array_dims(Parser *ps, AstTypeRef *out, const char *comp) {
    if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
    if (accept(ps, "[")) {
        if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
        if (accept(ps, "[")) {
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
            if (accept(ps, "[")) {
                fail(ps, "4D array type not supported");
                return 0;
            }
            *out = ast_ty_ref_array(comp, 3);
        } else {
            *out = ast_ty_ref_array(comp, 1);
        }
    } else {
        *out = ast_ty_ref_array(comp, 0);
    }
    return 1;
}

/* IDENT ('.' IDENT)* → 点分名（调用方 free）。只吃掉「点号后面紧跟标识符」
   的部分，所以 `java.io.PrintStream out;` 里的变量名不会被吞掉。 */
static char *parse_qualified_name(Parser *ps) {
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) return NULL;
    size_t cap = strlen(ps->t[ps->pos].text) + 1;
    char *buf = malloc(cap);
    if (!buf) {
        fail(ps, "out of memory");
        return NULL;
    }
    strcpy(buf, ps->t[ps->pos].text);
    ps->pos++;
    while (tok_is(ps, ps->pos, ".") && ps->pos + 1 < ps->n &&
           ps->t[ps->pos + 1].kind == TK_IDENT) {
        const char *seg = ps->t[ps->pos + 1].text;
        size_t need = strlen(buf) + strlen(seg) + 2;
        char *nb = realloc(buf, need);
        if (!nb) {
            free(buf);
            fail(ps, "out of memory");
            return NULL;
        }
        buf = nb;
        strcat(buf, ".");
        strcat(buf, seg);
        ps->pos += 2;
    }
    return buf;
}

/* 前面是不是「点分名 + '('」，即全限定名的对象创建 `new a.b.C(...)` */
static int qualified_call_ahead(Parser *ps) {
    int p = ps->pos;
    if (p >= ps->n || ps->t[p].kind != TK_IDENT) return 0;
    p++;
    int dots = 0;
    while (p + 1 < ps->n && tok_is(ps, p, ".") && ps->t[p + 1].kind == TK_IDENT) {
        p += 2;
        dots++;
    }
    return dots > 0 && tok_is(ps, p, "(");
}

static int parse_type(Parser *ps, AstTypeRef *out) {
    if (accept(ps, "int")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_INT_ARRAY, AST_TY_INT_ARRAY2,
                                     AST_TY_INT_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_INT);
        return 1;
    }
    if (accept(ps, "long")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_LONG_ARRAY, AST_TY_LONG_ARRAY2,
                                     AST_TY_LONG_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_LONG);
        return 1;
    }
    if (accept(ps, "float")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_FLOAT_ARRAY, AST_TY_FLOAT_ARRAY2,
                                     AST_TY_FLOAT_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_FLOAT);
        return 1;
    }
    if (accept(ps, "double")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_DOUBLE_ARRAY, AST_TY_DOUBLE_ARRAY2,
                                     AST_TY_DOUBLE_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_DOUBLE);
        return 1;
    }
    if (accept(ps, "byte")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_BYTE_ARRAY, AST_TY_BYTE_ARRAY2,
                                     AST_TY_BYTE_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_BYTE);
        return 1;
    }
    if (accept(ps, "char")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_CHAR_ARRAY, AST_TY_CHAR_ARRAY2,
                                     AST_TY_CHAR_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_CHAR);
        return 1;
    }
    if (accept(ps, "short")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_SHORT_ARRAY, AST_TY_SHORT_ARRAY2,
                                     AST_TY_SHORT_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_SHORT);
        return 1;
    }
    if (accept(ps, "boolean")) { *out = ast_ty_builtin(AST_TY_BOOL); return 1; }
    if (accept(ps, "void")) { *out = ast_ty_builtin(AST_TY_VOID); return 1; }
    if (accept(ps, "String")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_STRING_ARRAY, AST_TY_STRING_ARRAY2,
                                     AST_TY_STRING_ARRAY3);
        }
        *out = ast_ty_builtin(AST_TY_STRING);
        return 1;
    }
    if (accept(ps, "Object")) {
        if (accept(ps, "[")) {
            return finish_ref_array_dims(ps, out, "java/lang/Object");
        }
        *out = ast_ty_object("java/lang/Object");
        return 1;
    }
    /* 引用类型：本编译单元里声明过的类（含前向引用），或点分全限定名
       （`java.io.PrintStream`——rt 里没有 import，只能写全名） */
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        const AstClass *cl = ast_find_class(ps->p, ps->t[ps->pos].text);
        if (cl) {
            const char *cname = cl->name;
            ps->pos++;
            if (accept(ps, "[")) {
                return finish_ref_array_dims(ps, out, cname);
            }
            *out = ast_ty_object(cname);
            return 1;
        }
        if (tok_is(ps, ps->pos + 1, ".")) {
            char *q = parse_qualified_name(ps);
            if (!q) return 0;
            if (accept(ps, "[")) {
                int ok = finish_ref_array_dims(ps, out, q);
                free(q);
                return ok;
            }
            *out = ast_ty_object(q);
            return 1;
        }
        /* 其余简单标识符也按引用类型接受（可能是 import / 同包 / classpath 上的
           外部类，例如另一个编译单元编译出的类）；能否解析由 names / sema 判定。 */
        {
            char *q = dup_text(ps->t[ps->pos].text);
            if (!q) return 0;
            ps->pos++;
            if (accept(ps, "[")) {
                int ok = finish_ref_array_dims(ps, out, q);
                free(q);
                return ok;
            }
            *out = ast_ty_object(q);
            return 1;
        }
    }
    return 0;
}

/* 吃掉 Type... 的三个 '.'（lexer 拆成三个符号） */
static int accept_ellipsis(Parser *ps) {
    if (tok_is(ps, ps->pos, ".") && tok_is(ps, ps->pos + 1, ".") &&
        tok_is(ps, ps->pos + 2, ".")) {
        ps->pos += 3;
        return 1;
    }
    return 0;
}

/* 元素类型 → 一维数组类型（varargs 形参） */
static AstTypeRef type_as_array1(AstTypeRef elem) {
    switch (elem.kind) {
        case AST_TY_INT: return ast_ty_builtin(AST_TY_INT_ARRAY);
        case AST_TY_LONG: return ast_ty_builtin(AST_TY_LONG_ARRAY);
        case AST_TY_FLOAT: return ast_ty_builtin(AST_TY_FLOAT_ARRAY);
        case AST_TY_DOUBLE: return ast_ty_builtin(AST_TY_DOUBLE_ARRAY);
        case AST_TY_BYTE: return ast_ty_builtin(AST_TY_BYTE_ARRAY);
        case AST_TY_CHAR: return ast_ty_builtin(AST_TY_CHAR_ARRAY);
        case AST_TY_SHORT: return ast_ty_builtin(AST_TY_SHORT_ARRAY);
        case AST_TY_STRING: return ast_ty_builtin(AST_TY_STRING_ARRAY);
        case AST_TY_OBJECT:
            if (elem.cls && strcmp(elem.cls, "java/lang/String") == 0)
                return ast_ty_builtin(AST_TY_STRING_ARRAY);
            return ast_ty_ref_array(elem.cls ? elem.cls : "java/lang/Object", 0);
        default:
            return ast_ty_builtin(AST_TY_VOID);
    }
}

static void parse_params(Parser *ps, AstMethod *m) {
    if (!accept(ps, "(")) { fail(ps, "expected '('"); return; }
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
        if (m->is_varargs) {
            fail(ps, "varargs parameter must be the last parameter");
            return;
        }
        AstTypeRef type;
        if (!parse_type(ps, &type)) {
            fail(ps, "expected parameter type");
            return;
        }
        if (type.kind == AST_TY_VOID) { fail(ps, "void parameter"); return; }
        int is_va = 0;
        if (accept_ellipsis(ps)) {
            AstTypeRef arr = type_as_array1(type);
            if (arr.kind == AST_TY_VOID) {
                fail(ps, "unsupported varargs element type");
                return;
            }
            type = arr;
            is_va = 1;
        }
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected parameter name");
            return;
        }
        AstParam *params = realloc(m->params, (size_t)(m->param_count + 1) * sizeof(*params));
        if (!params) { fail(ps, "out of memory"); return; }
        m->params = params;
        m->params[m->param_count].name = dup_text(ps->t[ps->pos].text);
        if (!m->params[m->param_count].name) { fail(ps, "out of memory"); return; }
        m->params[m->param_count].type = type;
        m->param_count++;
        if (is_va) m->is_varargs = 1;
        ps->pos++;
        if (!accept(ps, ",")) break;
    }
    expect(ps, ")");
}

/* 方法/构造器的 throws 子句：throws Type1, Type2 */
static void parse_throws(Parser *ps, AstMethod *m) {
    if (!accept(ps, "throws")) return;
    for (;;) {
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected exception type in throws clause");
            return;
        }
        char *qn = parse_qualified_name(ps);
        if (!qn) {
            fail(ps, "expected exception type in throws clause");
            return;
        }
        char **tmp = realloc(m->throws_names,
                             (size_t)(m->throws_count + 1) * sizeof(char *));
        if (!tmp) {
            free(qn);
            fail(ps, "out of memory");
            return;
        }
        m->throws_names = tmp;
        m->throws_names[m->throws_count] = qn;
        m->throws_count++;
        if (!accept(ps, ",")) break;
    }
}

/* enum E { A, B } → 自包含类：name/ordinal 字段、私有构造、静态常量、values/name/ordinal */
static void parse_enum_body(Parser *ps, AstClass *cl) {
    char *names[64];
    int nconst = 0;
    while (!ps->failed && ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        if (nconst >= 64) { fail(ps, "too many enum constants"); return; }
        names[nconst] = dup_text(ps->t[ps->pos].text);
        if (!names[nconst]) { fail(ps, "out of memory"); return; }
        nconst++;
        ps->pos++;
        if (accept(ps, ",")) continue;
        break;
    }
    accept(ps, ";");
    /* 跳过可选的额外成员直至 } —— 半步 enum 不解析自定义方法 */
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) ps->pos++;

    /* String name; int ordinal; */
    AstField *fields = calloc((size_t)(2 + nconst), sizeof(AstField));
    AstMethod *methods = calloc(4, sizeof(AstMethod));
    if (!fields || !methods) {
        fail(ps, "out of memory");
        free(fields); free(methods);
        for (int i = 0; i < nconst; i++) free(names[i]);
        return;
    }
    cl->fields = fields;
    cl->field_count = 2 + nconst;
    /* 字段名避开与 name()/ordinal() 冲突（本工程禁止同名字段/方法） */
    fields[0].name = dup_text("$name");
    fields[0].type = ast_ty_builtin(AST_TY_STRING);
    fields[0].access = AST_ACCESS_PRIVATE;
    fields[1].name = dup_text("$ordinal");
    fields[1].type = ast_ty_builtin(AST_TY_INT);
    fields[1].access = AST_ACCESS_PRIVATE;

    /* private E(String name, int ordinal) { this.name=name; this.ordinal=ordinal; } */
    AstMethod *ctor = &methods[0];
    memset(ctor, 0, sizeof(*ctor));
    ctor->name = dup_text("<init>");
    ctor->is_ctor = 1;
    ctor->access = AST_ACCESS_PRIVATE;
    ctor->return_type = ast_ty_builtin(AST_TY_VOID);
    ctor->params = calloc(2, sizeof(AstParam));
    ctor->param_count = 2;
    ctor->params[0].name = dup_text("name");
    ctor->params[0].type = ast_ty_builtin(AST_TY_STRING);
    ctor->params[1].name = dup_text("ordinal");
    ctor->params[1].type = ast_ty_builtin(AST_TY_INT);
    {
        AstStmt *body = calloc(2, sizeof(AstStmt));
        AstExpr *th0 = new_node(AST_EX_NAME);
        AstExpr *nv0 = new_node(AST_EX_NAME);
        AstExpr *th1 = new_node(AST_EX_NAME);
        AstExpr *nv1 = new_node(AST_EX_NAME);
        if (!body || !th0 || !nv0 || !th1 || !nv1) { fail(ps, "out of memory"); return; }
        th0->u.name.name = dup_text("this");
        nv0->u.name.name = dup_text("name");
        th1->u.name.name = dup_text("this");
        nv1->u.name.name = dup_text("ordinal");
        body[0].kind = AST_ST_FIELD_STORE;
        body[0].object = th0;
        body[0].name = dup_text("$name");
        body[0].expr = nv0;
        body[1].kind = AST_ST_FIELD_STORE;
        body[1].object = th1;
        body[1].name = dup_text("$ordinal");
        body[1].expr = nv1;
        ctor->body.items = body;
        ctor->body.count = 2;
    }

    for (int i = 0; i < nconst; i++) {
        AstField *f = &fields[2 + i];
        f->name = names[i];
        f->type = ast_ty_object(cl->name);
        f->is_static = 1;
        f->access = AST_ACCESS_PUBLIC;
        AstExpr *ne = new_node(AST_EX_NEW_OBJECT);
        if (!ne) { fail(ps, "out of memory"); return; }
        ne->u.new_object.cls = dup_text(cl->name);
        ne->u.new_object.arg_count = 2;
        ne->u.new_object.args = calloc(2, sizeof(AstExpr *));
        AstExpr *sn = new_node(AST_EX_STRING);
        AstExpr *ord = new_node(AST_EX_INT);
        if (!ne->u.new_object.cls || !ne->u.new_object.args || !sn || !ord) {
            fail(ps, "out of memory");
            return;
        }
        sn->u.string = dup_text(names[i]);
        ord->u.int_value = i;
        ne->u.new_object.args[0] = sn;
        ne->u.new_object.args[1] = ord;
        f->init = ne;
    }

    /* public String name() { return this.name; } */
    AstMethod *mn = &methods[1];
    memset(mn, 0, sizeof(*mn));
    mn->name = dup_text("name");
    mn->return_type = ast_ty_builtin(AST_TY_STRING);
    mn->access = AST_ACCESS_PUBLIC;
    {
        AstStmt *st = calloc(1, sizeof(AstStmt));
        AstExpr *th = new_node(AST_EX_NAME);
        AstExpr *fld = new_node(AST_EX_FIELD);
        if (!st || !th || !fld) { fail(ps, "out of memory"); return; }
        th->u.name.name = dup_text("this");
        fld->u.field.object = th;
        fld->u.field.name = dup_text("$name");
        st->kind = AST_ST_RETURN;
        st->expr = fld;
        mn->body.items = st;
        mn->body.count = 1;
    }

    AstMethod *mo = &methods[2];
    memset(mo, 0, sizeof(*mo));
    mo->name = dup_text("ordinal");
    mo->return_type = ast_ty_builtin(AST_TY_INT);
    mo->access = AST_ACCESS_PUBLIC;
    {
        AstStmt *st = calloc(1, sizeof(AstStmt));
        AstExpr *th = new_node(AST_EX_NAME);
        AstExpr *fld = new_node(AST_EX_FIELD);
        if (!st || !th || !fld) { fail(ps, "out of memory"); return; }
        th->u.name.name = dup_text("this");
        fld->u.field.object = th;
        fld->u.field.name = dup_text("$ordinal");
        st->kind = AST_ST_RETURN;
        st->expr = fld;
        mo->body.items = st;
        mo->body.count = 1;
    }

    /* public static E[] values() { E[] a = new E[n]; a[i]=E.Ci; return a; } */
    AstMethod *mv = &methods[3];
    memset(mv, 0, sizeof(*mv));
    mv->name = dup_text("values");
    mv->return_type = ast_ty_ref_array(cl->name, 0);
    mv->is_static = 1;
    mv->access = AST_ACCESS_PUBLIC;
    {
        int ns = 2 + nconst;
        AstStmt *st = calloc((size_t)ns, sizeof(AstStmt));
        if (!st) { fail(ps, "out of memory"); return; }
        st[0].kind = AST_ST_DECL;
        st[0].type = ast_ty_ref_array(cl->name, 0);
        st[0].name = dup_text("$va");
        {
            AstExpr *na = new_node(AST_EX_NEW_ARRAY);
            AstExpr *sz = new_node(AST_EX_INT);
            if (!na || !sz || !st[0].name) { fail(ps, "out of memory"); return; }
            sz->u.int_value = nconst;
            na->u.new_array.elem_type = ast_ty_object(cl->name);
            na->u.new_array.size = sz;
            na->u.new_array.dims = 1;
            st[0].expr = na;
        }
        for (int i = 0; i < nconst; i++) {
            AstExpr *ix = new_node(AST_EX_INT);
            AstExpr *cv = new_node(AST_EX_NAME);
            if (!ix || !cv) { fail(ps, "out of memory"); return; }
            ix->u.int_value = i;
            cv->u.name.name = dup_text(names[i]);
            /* 静态字段简单名：sema 解析为本类静态字段 */
            st[1 + i].kind = AST_ST_ARRAY_STORE;
            st[1 + i].name = dup_text("$va");
            st[1 + i].index = ix;
            st[1 + i].expr = cv;
            if (!st[1 + i].name || !cv->u.name.name) {
                fail(ps, "out of memory");
                return;
            }
        }
        AstExpr *retn = new_node(AST_EX_NAME);
        if (!retn) { fail(ps, "out of memory"); return; }
        retn->u.name.name = dup_text("$va");
        st[1 + nconst].kind = AST_ST_RETURN;
        st[1 + nconst].expr = retn;
        mv->body.items = st;
        mv->body.count = ns;
    }

    cl->methods = methods;
    cl->method_count = 4;
}

/* 解析一个类的成员表（'{' 之后到匹配的 '}' 之前） */
static void parse_class_body(Parser *ps, AstClass *cl) {
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        int before = ps->pos;
        int is_static = 0;
        int is_abstract = 0;
        int is_default = 0;
        int is_final = 0;
        int is_synchronized = 0;
        int is_native = 0;
        int access = AST_ACCESS_PACKAGE;
        parse_modifiers(ps, &is_static, &access, &is_abstract, &is_default,
                        &is_final, &is_synchronized, &is_native);

        /* 接口成员隐式 public（JLS 9.3、9.4）：没写访问修饰符时补上 */
        if (cl->is_interface && access == AST_ACCESS_PACKAGE) {
            access = AST_ACCESS_PUBLIC;
        }

        /* 构造器：名字与类名相同且紧跟 '('（JLS 8.8）。AST 里统一记为 <init>。 */
        if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
            strcmp(ps->t[ps->pos].text, cl->name) == 0 &&
            tok_is(ps, ps->pos + 1, "(")) {
            const Token *id = &ps->t[ps->pos];
            if (cl->is_interface) {
                fail_at(ps, id->line, id->col,
                        "invalid method declaration; return type required");
                break;
            }
            if (is_static) {
                fail_at(ps, id->line, id->col, "constructor cannot be static");
                break;
            }
            if (is_native) {
                fail_at(ps, id->line, id->col, "modifier native not allowed here");
                break;
            }
            AstMethod *methods = realloc(cl->methods,
                                         (size_t)(cl->method_count + 1) * sizeof(*methods));
            if (!methods) {
                fail(ps, "out of memory");
                break;
            }
            cl->methods = methods;
            AstMethod *m = &cl->methods[cl->method_count++];
            memset(m, 0, sizeof(*m));
            m->name = dup_text("<init>");
            if (!m->name) {
                fail(ps, "out of memory");
                break;
            }
            m->line = id->line;
            m->col = id->col;
            m->return_type = ast_ty_builtin(AST_TY_VOID);
            m->is_static = 0;
            m->is_ctor = 1;
            m->access = access;
            ps->pos++;                    /* 构造器名 */
            parse_params(ps, m);
            if (ps->failed) break;
            parse_throws(ps, m);
            if (ps->failed) break;
            m->body = parse_block(ps);
            continue;
        }

        AstTypeRef ty;
        if (!parse_type(ps, &ty)) {
            if (ps->failed) break;
            ps->pos = before + 1;
            continue;
        }
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            ps->pos = before + 1;
            continue;
        }

        const char *name = ps->t[ps->pos].text;
        int name_line = ps->t[ps->pos].line;
        int name_col = ps->t[ps->pos].col;
        ps->pos++;

        /* type name( → 方法；否则 → 字段 */
        if (tok_is(ps, ps->pos, "(")) {
            AstMethod *methods = realloc(cl->methods,
                                         (size_t)(cl->method_count + 1) * sizeof(*methods));
            if (!methods) {
                fail(ps, "out of memory");
                break;
            }
            cl->methods = methods;
            AstMethod *m = &cl->methods[cl->method_count++];
            memset(m, 0, sizeof(*m));
            m->name = dup_text(name);
            if (!m->name) {
                fail(ps, "out of memory");
                break;
            }
            m->line = name_line;
            m->col = name_col;
            m->return_type = ty;
            m->is_static = is_static;
            m->is_synchronized = is_synchronized;
            m->access = access;

            parse_params(ps, m);
            if (ps->failed) break;
            parse_throws(ps, m);
            if (ps->failed) break;

            /* 修饰符组合与接口成员限制（JLS 8.4.3、9.3、9.4）。
               javac 把这几类错误都报在方法名上，这里保持一致。 */
            if (is_static && is_abstract) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: abstract and static");
                break;
            }
            if (is_abstract && access == AST_ACCESS_PRIVATE) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: abstract and private");
                break;
            }
            if (is_default && access == AST_ACCESS_PRIVATE) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: private and default");
                break;
            }
            if (cl->is_interface && access == AST_ACCESS_PROTECTED) {
                fail_at(ps, m->line, m->col,
                        "modifier protected not allowed here");
                break;
            }
            if (cl->is_interface && is_final) {
                fail_at(ps, m->line, m->col, "modifier final not allowed here");
                break;
            }

            if (is_abstract && is_native) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: abstract and native");
                break;
            }
            if (is_native && cl->is_interface) {
                fail_at(ps, m->line, m->col, "modifier native not allowed here");
                break;
            }
            /* 抽象方法与接口方法（JLS 8.4.3、9.4）：
               - 没有方法体（直接 ';'）→ abstract；类里写这种必须带 abstract 修饰符，
                 接口里则是默认情形；
               - native 方法同样没有方法体，实现由 VM 的原生注册表提供（JLS 8.4.3.1
                 要求 native 方法必须带方法体语义，只是实现不在 class 文件里）；
               - default 方法必须有方法体；
               - 接口里既不是 default 也不是 static 的方法只能是抽象方法。 */
            if (tok_is(ps, ps->pos, ";")) {
                if (is_default) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
                }
                if (is_native) {
                    ps->pos++;
                    m->is_native = 1;
                    continue;
                }
                /* 接口私有方法必须有方法体（JLS 9.4）：它不能是抽象的 */
                if (cl->is_interface && access == AST_ACCESS_PRIVATE) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
                }
                if (!cl->is_interface && !is_abstract) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
                }
                ps->pos++;
                m->is_abstract = 1;
                continue;
            }
            if (is_abstract) {
                fail_at(ps, m->line, m->col,
                        cl->is_interface
                            ? "interface abstract methods cannot have body"
                            : "abstract methods cannot have a body");
                break;
            }
            if (is_native) {
                fail_at(ps, m->line, m->col, "native methods cannot have a body");
                break;
            }
            /* 接口里只有 default / static / private 三类方法能带方法体
               （JLS 9.4：private 方法必须有体，且不能是 abstract） */
            if (cl->is_interface && !is_default && !is_static &&
                access != AST_ACCESS_PRIVATE) {
                fail_at(ps, m->line, m->col,
                        "interface abstract methods cannot have body");
                break;
            }
            m->is_default = is_default;
            m->body = parse_block(ps);
            continue;
        }

        if (ty.kind == AST_TY_VOID) {
            fail_at(ps, name_line, name_col, "field type cannot be void");
            break;
        }
        /* 接口字段隐式 public static final（JLS 9.3）：
           写 private/protected 没有意义，javac 直接拒绝 */
        if (cl->is_interface && access == AST_ACCESS_PRIVATE) {
            fail_at(ps, name_line, name_col, "modifier private not allowed here");
            break;
        }
        if (cl->is_interface && access == AST_ACCESS_PROTECTED) {
            fail_at(ps, name_line, name_col, "modifier protected not allowed here");
            break;
        }
        AstField *fields = realloc(cl->fields,
                                   (size_t)(cl->field_count + 1) * sizeof(*fields));
        if (!fields) {
            fail(ps, "out of memory");
            break;
        }
        cl->fields = fields;
        AstField *f = &cl->fields[cl->field_count++];
        memset(f, 0, sizeof(*f));
        f->name = dup_text(name);
        if (!f->name) {
            fail(ps, "out of memory");
            break;
        }
        f->line = name_line;
        f->col = name_col;
        f->type = ty;
        /* JLS 9.3：接口字段隐式 public static final */
        f->is_static = cl->is_interface ? 1 : is_static;
        f->is_final = cl->is_interface ? 1 : is_final;
        f->access = access;
        f->init = NULL;
        if (accept(ps, "=")) {
            f->init = parse_expr(ps);
            if (!f->init) break;
        }
        expect(ps, ";");
    }
}

/* 往 cl 的父接口列表追加一个名字 */
static int add_iface_name(AstClass *cl, const char *name) {
    char **tmp = realloc(cl->ifaces, (size_t)(cl->iface_count + 1) * sizeof(*tmp));
    if (!tmp) return -1;
    cl->ifaces = tmp;
    cl->ifaces[cl->iface_count] = dup_text(name);
    if (!cl->ifaces[cl->iface_count]) return -1;
    cl->iface_count++;
    return 0;
}

/* 逗号分隔的简单名列表：A, B, C */
static int parse_iface_list(Parser *ps, AstClass *cl) {
    while (!ps->failed && ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        if (add_iface_name(cl, ps->t[ps->pos].text) != 0) {
            fail(ps, "out of memory");
            return -1;
        }
        ps->pos++;
        if (!accept(ps, ",")) break;
    }
    return 0;
}

int parse_program(const Token *t, int n, const char *src_name, AstProgram *p) {
    memset(p, 0, sizeof(*p));
    p->src_name = src_name ? src_name : "<input>";
    Parser ps;
    ps.t = t;
    ps.n = n;
    ps.pos = 0;
    ps.src_name = p->src_name;
    ps.p = p;
    ps.failed = 0;

    /* package 声明（JLS 7.3）：只能在编译单元最前面，形如 package a.b.c; */
    int h = 0;   /* 头部（package / import）之后第一个 token 的下标 */
    if (n > 1 && t[0].kind == TK_IDENT && strcmp(t[0].text, "package") == 0) {
        int i = 1;
        char buf[256];
        size_t at = 0;
        buf[0] = 0;
        while (i < n && t[i].kind == TK_IDENT) {
            size_t len = strlen(t[i].text);
            if (at + len + 2 >= sizeof(buf)) {
                fail_at(&ps, t[i].line, t[i].col, "package name too long");
                return -1;
            }
            if (at > 0) buf[at++] = '/';
            memcpy(buf + at, t[i].text, len);
            at += len;
            buf[at] = 0;
            i++;
            if (i < n && t[i].kind == TK_SYMBOL && strcmp(t[i].text, ".") == 0) {
                i++;
                continue;
            }
            break;
        }
        if (i >= n || t[i].kind != TK_SYMBOL || strcmp(t[i].text, ";") != 0) {
            fail_at(&ps, t[i < n ? i : n - 1].line, t[i < n ? i : n - 1].col,
                    "expected ';' after package declaration");
            return -1;
        }
        p->pkg = dup_text(buf);
        if (!p->pkg) {
            fail_at(&ps, t[0].line, t[0].col, "out of memory");
            return -1;
        }
        h = i + 1;
    }

    /* import 声明（JLS 7.5）：位于 package 之后、类型声明之前。
       单类型导入 `import a.b.C;` 与按需导入 `import a.b.*;`；
       源码形态的点分名原样存入 AST，名称解析阶段再归一成二进制名。 */
    while (h < n && t[h].kind == TK_IDENT && strcmp(t[h].text, "import") == 0) {
        const Token *imp = &t[h];
        ps.pos = h + 1;
        if (cur_is(&ps, "static")) {
            fail_at(&ps, imp->line, imp->col, "static import is not supported");
            return -1;
        }
        char name[512];
        size_t at = 0;
        name[0] = 0;
        int is_wildcard = 0;
        for (;;) {
            if (ps.pos >= ps.n || ps.t[ps.pos].kind != TK_IDENT) {
                fail_at(&ps, imp->line, imp->col,
                        "expected identifier in import declaration");
                return -1;
            }
            const char *seg = ps.t[ps.pos].text;
            size_t len = strlen(seg);
            if (at + len + 2 >= sizeof(name)) {
                fail_at(&ps, ps.t[ps.pos].line, ps.t[ps.pos].col,
                        "import name too long");
                return -1;
            }
            if (at > 0) name[at++] = '.';
            memcpy(name + at, seg, len);
            at += len;
            name[at] = 0;
            ps.pos++;
            if (!accept(&ps, ".")) break;
            if (accept(&ps, "*")) {
                is_wildcard = 1;
                break;
            }
        }
        if (!accept(&ps, ";")) {
            fail_at(&ps, imp->line, imp->col,
                    "expected ';' after import declaration");
            return -1;
        }
        AstImport *arr = realloc(p->imports,
                                 (size_t)(p->import_count + 1) * sizeof(*arr));
        if (!arr) {
            fail_at(&ps, imp->line, imp->col, "out of memory");
            return -1;
        }
        p->imports = arr;
        AstImport *im = &p->imports[p->import_count];
        memset(im, 0, sizeof(*im));
        im->name = dup_text(name);
        if (!im->name) {
            fail_at(&ps, imp->line, imp->col, "out of memory");
            return -1;
        }
        im->is_wildcard = is_wildcard;
        im->line = imp->line;
        im->col = imp->col;
        p->import_count++;
        h = ps.pos;
    }

    /* import 只能出现在类型声明之前：顶层再出现 import 就是语法错误 */
    {
        int depth = 0;
        for (int k = h; k < n; k++) {
            if (t[k].kind == TK_LITERAL || t[k].kind == TK_EOF) continue;
            if (strcmp(t[k].text, "{") == 0) depth++;
            else if (strcmp(t[k].text, "}") == 0) {
                if (depth > 0) depth--;
            } else if (depth == 0 && t[k].kind == TK_IDENT &&
                       strcmp(t[k].text, "import") == 0) {
                fail_at(&ps, t[k].line, t[k].col,
                        "import declaration must appear before type declarations");
                return -1;
            }
        }
    }

    /* 第 0 遍：先收集所有顶层类型声明（类与接口），使类型、extends 与
       implements 都支持前向引用（javac 的做法是先建符号表再解析成员） */
    int *braces = NULL;
    int brace_cap = 0;
    for (int i = h; i + 1 < n && !ps.failed; i++) {
        if (t[i].kind == TK_LITERAL || t[i].kind == TK_EOF) continue;
        int is_iface = strcmp(t[i].text, "interface") == 0;
        int is_enum = strcmp(t[i].text, "enum") == 0;
        if (!is_iface && !is_enum && strcmp(t[i].text, "class") != 0) continue;
        if (t[i + 1].kind != TK_IDENT) continue;

        /* 关键字前的修饰符：public / abstract / final */
        int is_public = 0, is_abstract = 0, is_final = 0;
        for (int k = i - 1; k >= 0 && t[k].kind == TK_IDENT; k--) {
            if (strcmp(t[k].text, "public") == 0) is_public = 1;
            else if (strcmp(t[k].text, "abstract") == 0) is_abstract = 1;
            else if (strcmp(t[k].text, "final") == 0) is_final = 1;
            else break;
        }
        if (is_iface && is_final) {
            fail_at(&ps, t[i].line, t[i].col,
                    "illegal combination of modifiers: interface and final");
            break;
        }
        if (is_enum && is_abstract) {
            fail_at(&ps, t[i].line, t[i].col,
                    "illegal combination of modifiers: enum and abstract");
            break;
        }

        AstClass *classes = realloc(p->classes,
                                    (size_t)(p->class_count + 1) * sizeof(*classes));
        if (!classes) {
            fail_at(&ps, t[i].line, t[i].col, "out of memory");
            break;
        }
        p->classes = classes;
        AstClass *cl = &p->classes[p->class_count];
        memset(cl, 0, sizeof(*cl));
        cl->name = dup_text(t[i + 1].text);
        cl->src_name = p->src_name;
        cl->line = t[i].line;
        cl->col = t[i].col;
        cl->is_public = is_public;
        cl->is_interface = is_iface;
        cl->is_enum = is_enum;
        cl->is_abstract = is_iface || is_abstract;
        if (!cl->name) {
            fail_at(&ps, t[i].line, t[i].col, "out of memory");
            break;
        }
        if (ast_find_class(p, cl->name) != NULL) {
            fail_at(&ps, t[i].line, t[i].col, "duplicate class definition");
            break;
        }

        /* 头部：class C extends S implements I, J / interface I extends A, B；enum 无继承 */
        int j = i + 2;
        if (!is_iface && !is_enum && j + 1 < n && t[j].kind == TK_IDENT &&
            strcmp(t[j].text, "extends") == 0 && t[j + 1].kind == TK_IDENT) {
            cl->super_name = dup_text(t[j + 1].text);
            if (!cl->super_name) {
                fail_at(&ps, t[i].line, t[i].col, "out of memory");
                break;
            }
            j += 2;
        }
        if (!is_enum && j < n && t[j].kind == TK_IDENT &&
            ((!is_iface && strcmp(t[j].text, "implements") == 0) ||
             (is_iface && strcmp(t[j].text, "extends") == 0))) {
            ps.pos = j + 1;
            if (parse_iface_list(&ps, cl) != 0) break;
            j = ps.pos;
        }

        int brace = find_tok(t, n, "{", j);
        if (brace < 0) {
            fail_at(&ps, t[i].line, t[i].col,
                    is_iface ? "missing interface body"
                             : (is_enum ? "missing enum body" : "missing class body"));
            break;
        }
        p->class_count++;

        if (p->class_count > brace_cap) {
            int cap = brace_cap ? brace_cap * 2 : 4;
            int *tmp = realloc(braces, (size_t)cap * sizeof(*tmp));
            if (!tmp) {
                fail_at(&ps, t[i].line, t[i].col, "out of memory");
                break;
            }
            braces = tmp;
            brace_cap = cap;
        }
        braces[p->class_count - 1] = brace;
    }

    if (p->class_count == 0 && !ps.failed) {
        int line = n > 0 ? t[n - 1].line : 1;
        fail_at(&ps, line, 1, "missing class declaration");
    }

    /* 第 1 遍：按源码顺序解析每个类体 */
    for (int c = 0; c < p->class_count && !ps.failed; c++) {
        ps.pos = braces[c] + 1;
        if (p->classes[c].is_enum) parse_enum_body(&ps, &p->classes[c]);
        else parse_class_body(&ps, &p->classes[c]);
        if (ps.failed) break;
        expect(&ps, "}");
    }
    free(braces);
    return ps.failed ? -1 : 0;
}
