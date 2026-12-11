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
static int parse_case_const(Parser *ps, int32_t *out);
static AstBlock parse_switch_body(Parser *ps);
static void parse_switch(Parser *ps, AstStmt *out);
static AstExpr *parse_expr(Parser *ps);
static int parse_type(Parser *ps, AstTypeRef *out);
static void parse_for(Parser *ps, AstStmt *out);

/* instanceof / 强转右侧的类型名：本单元类 + String + Object */
static int parser_is_type_name(const Parser *ps, const char *name) {
    if (!name) return 0;
    if (strcmp(name, "String") == 0 || strcmp(name, "Object") == 0) return 1;
    return ast_find_class(ps->p, name) != NULL;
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
        default: return NULL;
    }
}

/* 试解析 instanceof/引用强转目标：成功返回 malloc 字符串（类名或 [I 等），失败回滚 pos */
static char *try_parse_typeop_type(Parser *ps) {
    int save = ps->pos;
    AstType one = AST_TY_VOID, two = AST_TY_VOID;
    int is_prim = 0;

    if (accept(ps, "int")) {
        one = AST_TY_INT_ARRAY; two = AST_TY_INT_ARRAY2; is_prim = 1;
    } else if (accept(ps, "long")) {
        one = AST_TY_LONG_ARRAY; two = AST_TY_LONG_ARRAY2; is_prim = 1;
    } else if (accept(ps, "float")) {
        one = AST_TY_FLOAT_ARRAY; two = AST_TY_FLOAT_ARRAY2; is_prim = 1;
    } else if (accept(ps, "double")) {
        one = AST_TY_DOUBLE_ARRAY; two = AST_TY_DOUBLE_ARRAY2; is_prim = 1;
    } else if (accept(ps, "byte")) {
        one = AST_TY_BYTE_ARRAY; two = AST_TY_BYTE_ARRAY2; is_prim = 1;
    } else if (accept(ps, "char")) {
        one = AST_TY_CHAR_ARRAY; two = AST_TY_CHAR_ARRAY2; is_prim = 1;
    } else if (accept(ps, "short")) {
        one = AST_TY_SHORT_ARRAY; two = AST_TY_SHORT_ARRAY2; is_prim = 1;
    } else if (accept(ps, "String")) {
        if (!accept(ps, "[")) return dup_text("String");
        one = AST_TY_STRING_ARRAY; two = AST_TY_STRING_ARRAY2;
    } else if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
               parser_is_type_name(ps, ps->t[ps->pos].text)) {
        const char *name = ps->t[ps->pos].text;
        ps->pos++;
        if (accept(ps, "[")) {
            /* 仅支持 String[]，任意类的数组不做 */
            ps->pos = save;
            return NULL;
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
        if (!accept(ps, "]") || accept(ps, "[")) {
            ps->pos = save;
            return NULL;
        }
        kind = two;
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

static char *decode_string(const char *tok) {
    const char *p = tok;
    if (!p) return NULL;
    if (*p == '"') p++;
    /* 转义只会变短，\uXXXX 最多展开成 3 字节的 UTF-8，留 4 字节余量足够 */
    size_t cap = strlen(p) + 5;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t k = 0;
    while (*p && k + 1 < cap) {
        if (*p == '"') break;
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

static AstExpr *parse_primary(Parser *ps) {
    if (ps->failed) return NULL;
    const Token *t = cur_tok(ps);
    if (cur_is(ps, "new")) {
        ps->pos++;
        /* new Foo(args)：任意本编译单元里声明的类；new int|String[n]：数组 */
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
            tok_is(ps, ps->pos + 1, "(")) {
            const char *cls_name = ps->t[ps->pos].text;
            ps->pos++;
            AstExpr *e = new_node(AST_EX_NEW_OBJECT);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, t);
            e->ty = ast_ty_object(cls_name);
            e->u.new_object.cls = dup_text(cls_name);
            if (!e->u.new_object.cls) { fail(ps, "out of memory"); return NULL; }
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
        else {
            fail(ps, "array element type must be int, long, float, double, byte, char, short, or String");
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
                fail(ps, "3D array creation not supported");
                return NULL;
            }
        }
        AstExpr *e = new_node(AST_EX_NEW_ARRAY);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.new_array.elem_type = elem;
        e->u.new_array.size = size;
        e->u.new_array.size2 = size2;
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
        if (accept(ps, "[")) {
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
    const Token *t = cur_tok(ps);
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
        /* 基本类型标量强转：(int) / (long) / (float) / (double) */
        if ((cur_is(ps, "int") || cur_is(ps, "long") || cur_is(ps, "float") ||
             cur_is(ps, "double")) &&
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

static AstExpr *parse_expr(Parser *ps) {
    return parse_logic_or(ps);
}

static int at_println(Parser *ps) {
    return tok_is(ps, ps->pos, "System") && tok_is(ps, ps->pos + 1, ".") &&
           tok_is(ps, ps->pos + 2, "out") && tok_is(ps, ps->pos + 3, ".") &&
           tok_is(ps, ps->pos + 4, "println") && tok_is(ps, ps->pos + 5, "(");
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

    if (at_println(ps)) {
        ps->pos += 6;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        accept(ps, ";");
        out->kind = AST_ST_PRINT;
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
        accept(ps, ";");
        out->kind = AST_ST_BREAK;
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
        out->then_block = parse_block(ps);
        if (ps->failed) return;
        if (accept(ps, "else")) {
            if (cur_is(ps, "if")) {
                AstStmt nested;
                parse_stmt(ps, &nested);
                if (ps->failed) return;
                out->else_block.items = malloc(sizeof(AstStmt));
                if (!out->else_block.items) {
                    fail(ps, "out of memory");
                    return;
                }
                out->else_block.items[0] = nested;
                out->else_block.count = 1;
            } else {
                out->else_block = parse_block(ps);
            }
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
            AstTypeRef ty;
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected exception type in catch");
                free(catches);
                return;
            }
            ty = ast_ty_object(ps->t[ps->pos].text);
            ps->pos++;
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected catch variable name");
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
                    free(catches);
                    return;
                }
                catches = tmp;
            }
            catches[n].type_name = dup_text(ty.cls);
            catches[n].var_name = dup_text(vname);
            catches[n].line = cline;
            catches[n].col = ccol;
            catches[n].body = parse_block(ps);
            if (ps->failed || !catches[n].type_name || !catches[n].var_name) {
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
        if (n == 0 && !out->has_finally) {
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
        out->then_block = parse_block(ps);
        return;
    }

    if (cur_is(ps, "for")) {
        parse_for(ps, out);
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

    if (cur_is(ps, "int") || cur_is(ps, "long") || cur_is(ps, "float") ||
        cur_is(ps, "double") ||
        cur_is(ps, "boolean") ||
        cur_is(ps, "String") ||
        cur_is(ps, "byte") || cur_is(ps, "char") || cur_is(ps, "short") ||
        (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
         ps->t[ps->pos + 1].kind == TK_IDENT)) {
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
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = e;
        return;
    }

    /* obj.field = v */
    if (ps->pos + 3 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, ".") &&
        ps->t[ps->pos + 2].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 3, "=")) {
        const char *obj_name = ps->t[ps->pos].text;
        const char *fname = ps->t[ps->pos + 2].text;
        int line = ps->t[ps->pos].line;
        int col = ps->t[ps->pos].col;
        ps->pos += 4;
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

        out->kind = AST_ST_FIELD_STORE;
        out->object = obj;
        out->name = dup_text(fname);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = value;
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
        if (accept(ps, "[")) {
            index2 = parse_expr(ps);
            if (ps->failed) return;
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
        }
        if (!accept(ps, "=")) { fail(ps, "expected '=' in array assignment"); return; }
        AstExpr *value = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");

        out->kind = AST_ST_ARRAY_STORE;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->index = index;
        out->index2 = index2;
        out->expr = value;
        return;
    }

    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "=")) {
        const char *name = ps->t[ps->pos].text;
        ps->pos += 2;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_ASSIGN;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = e;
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

static void parse_for(Parser *ps, AstStmt *out) {
    ps->pos++;                 /* for */
    expect(ps, "(");
    if (ps->failed) return;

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

    AstBlock body = parse_block(ps);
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

static int parse_case_const(Parser *ps, int32_t *out) {
    int neg = 0;
    if (cur_is(ps, "-")) {
        neg = 1;
        ps->pos++;
    }
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_NUMBER) {
        fail(ps, "expected integer constant in case label");
        return -1;
    }
    long v = strtol(ps->t[ps->pos].text, NULL, 10);
    ps->pos++;
    if (neg) v = -v;
    *out = (int32_t)v;
    return 0;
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
        if (parse_case_const(ps, &c->value) != 0) return;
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
                           int *saw_final) {
    int any = 0;
    if (saw_static) *saw_static = 0;
    if (access) *access = AST_ACCESS_PACKAGE;
    if (saw_abstract) *saw_abstract = 0;
    if (saw_default) *saw_default = 0;
    if (saw_final) *saw_final = 0;
    while (cur_is(ps, "public") || cur_is(ps, "private") ||
           cur_is(ps, "protected") || cur_is(ps, "static") ||
           cur_is(ps, "final") || cur_is(ps, "abstract") ||
           cur_is(ps, "default")) {
        if (cur_is(ps, "static")) {
            if (saw_static) *saw_static = 1;
        } else if (cur_is(ps, "abstract")) {
            if (saw_abstract) *saw_abstract = 1;
        } else if (cur_is(ps, "default")) {
            if (saw_default) *saw_default = 1;
        } else if (cur_is(ps, "final")) {
            if (saw_final) *saw_final = 1;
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

/* 已吃掉首个 '['：解析 ] 以及可选的第二层 []（三维拒绝） */
static int finish_array_dims(Parser *ps, AstTypeRef *out, AstType one, AstType two) {
    if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
    if (accept(ps, "[")) {
        if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
        if (accept(ps, "[")) {
            fail(ps, "3D array type not supported");
            return 0;
        }
        *out = ast_ty_builtin(two);
    } else {
        *out = ast_ty_builtin(one);
    }
    return 1;
}

static int parse_narrow_array_type(Parser *ps, AstTypeRef *out, AstType one, AstType two) {
    if (!accept(ps, "[")) {
        fail(ps, "byte/char/short only supported as array type");
        return 0;
    }
    return finish_array_dims(ps, out, one, two);
}

static int parse_type(Parser *ps, AstTypeRef *out) {
    if (accept(ps, "int")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_INT_ARRAY, AST_TY_INT_ARRAY2);
        }
        *out = ast_ty_builtin(AST_TY_INT);
        return 1;
    }
    if (accept(ps, "long")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_LONG_ARRAY, AST_TY_LONG_ARRAY2);
        }
        *out = ast_ty_builtin(AST_TY_LONG);
        return 1;
    }
    if (accept(ps, "float")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_FLOAT_ARRAY, AST_TY_FLOAT_ARRAY2);
        }
        *out = ast_ty_builtin(AST_TY_FLOAT);
        return 1;
    }
    if (accept(ps, "double")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_DOUBLE_ARRAY, AST_TY_DOUBLE_ARRAY2);
        }
        *out = ast_ty_builtin(AST_TY_DOUBLE);
        return 1;
    }
    if (accept(ps, "byte"))
        return parse_narrow_array_type(ps, out, AST_TY_BYTE_ARRAY, AST_TY_BYTE_ARRAY2);
    if (accept(ps, "char"))
        return parse_narrow_array_type(ps, out, AST_TY_CHAR_ARRAY, AST_TY_CHAR_ARRAY2);
    if (accept(ps, "short"))
        return parse_narrow_array_type(ps, out, AST_TY_SHORT_ARRAY, AST_TY_SHORT_ARRAY2);
    if (accept(ps, "boolean")) { *out = ast_ty_builtin(AST_TY_BOOL); return 1; }
    if (accept(ps, "void")) { *out = ast_ty_builtin(AST_TY_VOID); return 1; }
    if (accept(ps, "String")) {
        if (accept(ps, "[")) {
            return finish_array_dims(ps, out, AST_TY_STRING_ARRAY, AST_TY_STRING_ARRAY2);
        }
        *out = ast_ty_builtin(AST_TY_STRING);
        return 1;
    }
    if (accept(ps, "Object")) {
        *out = ast_ty_object("java/lang/Object");
        return 1;
    }
    /* 引用类型：本编译单元里声明过的类（含前向引用） */
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        const AstClass *cl = ast_find_class(ps->p, ps->t[ps->pos].text);
        if (cl) {
            ps->pos++;
            *out = ast_ty_object(cl->name);
            return 1;
        }
    }
    return 0;
}

static void parse_params(Parser *ps, AstMethod *m) {
    if (!accept(ps, "(")) { fail(ps, "expected '('"); return; }
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
        AstTypeRef type;
        if (!parse_type(ps, &type)) {
            fail(ps, "expected parameter type");
            return;
        }
        if (type.kind == AST_TY_VOID) { fail(ps, "void parameter"); return; }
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
        ps->pos++;
        if (!accept(ps, ",")) break;
    }
    expect(ps, ")");
}

/* 解析一个类的成员表（'{' 之后到匹配的 '}' 之前） */
static void parse_class_body(Parser *ps, AstClass *cl) {
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        int before = ps->pos;
        int is_static = 0;
        int is_abstract = 0;
        int is_default = 0;
        int is_final = 0;
        int access = AST_ACCESS_PACKAGE;
        parse_modifiers(ps, &is_static, &access, &is_abstract, &is_default,
                        &is_final);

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
            m->access = access;

            parse_params(ps, m);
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

            /* 抽象方法与接口方法（JLS 8.4.3、9.4）：
               - 没有方法体（直接 ';'）→ abstract；类里写这种必须带 abstract 修饰符，
                 接口里则是默认情形；
               - default 方法必须有方法体；
               - 接口里既不是 default 也不是 static 的方法只能是抽象方法。 */
            if (tok_is(ps, ps->pos, ";")) {
                if (is_default) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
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

    /* 第 0 遍：先收集所有顶层类型声明（类与接口），使类型、extends 与
       implements 都支持前向引用（javac 的做法是先建符号表再解析成员） */
    int *braces = NULL;
    int brace_cap = 0;
    for (int i = 0; i + 1 < n && !ps.failed; i++) {
        if (t[i].kind == TK_LITERAL || t[i].kind == TK_EOF) continue;
        int is_iface = strcmp(t[i].text, "interface") == 0;
        if (!is_iface && strcmp(t[i].text, "class") != 0) continue;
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
        cl->line = t[i].line;
        cl->col = t[i].col;
        cl->is_public = is_public;
        cl->is_interface = is_iface;
        cl->is_abstract = is_iface || is_abstract;
        if (!cl->name) {
            fail_at(&ps, t[i].line, t[i].col, "out of memory");
            break;
        }
        if (ast_find_class(p, cl->name) != NULL) {
            fail_at(&ps, t[i].line, t[i].col, "duplicate class definition");
            break;
        }

        /* 头部：class C extends S implements I, J / interface I extends A, B */
        int j = i + 2;
        if (!is_iface && j + 1 < n && t[j].kind == TK_IDENT &&
            strcmp(t[j].text, "extends") == 0 && t[j + 1].kind == TK_IDENT) {
            cl->super_name = dup_text(t[j + 1].text);
            if (!cl->super_name) {
                fail_at(&ps, t[i].line, t[i].col, "out of memory");
                break;
            }
            j += 2;
        }
        if (j < n && t[j].kind == TK_IDENT &&
            ((!is_iface && strcmp(t[j].text, "implements") == 0) ||
             (is_iface && strcmp(t[j].text, "extends") == 0))) {
            ps.pos = j + 1;
            if (parse_iface_list(&ps, cl) != 0) break;
            j = ps.pos;
        }

        int brace = find_tok(t, n, "{", j);
        if (brace < 0) {
            fail_at(&ps, t[i].line, t[i].col,
                    is_iface ? "missing interface body" : "missing class body");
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
        parse_class_body(&ps, &p->classes[c]);
        if (ps.failed) break;
        expect(&ps, "}");
    }
    free(braces);
    return ps.failed ? -1 : 0;
}
