#include "parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static IrExpr g_nodes[IR_MAX_EXPR_NODES];
static int g_used;

static IrExpr *new_node(IrExprKind kind) {
    if (g_used >= IR_MAX_EXPR_NODES) return NULL;
    IrExpr *e = &g_nodes[g_used++];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    return e;
}

typedef struct {
    const Token *t;
    int n;
    int pos;
    IrProgram *p;
    int failed;
} Parser;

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

static void fail(Parser *ps, const char *msg) {
    if (ps->failed) return;
    fprintf(stderr, "csgc: parse error at token %d: %s\n", ps->pos, msg);
    ps->failed = 1;
}

static void expect(Parser *ps, const char *s) {
    if (!accept(ps, s)) fail(ps, s);
}

static int find_tok(const Token *t, int n, const char *s, int from) {
    for (int i = from; i < n; i++) {
        if (t[i].kind == TK_LITERAL || t[i].kind == TK_EOF) continue;
        if (strcmp(t[i].text, s) == 0) return i;
    }
    return -1;
}

static int locals_find(IrLocals *l, const char *name) {
    for (int i = 0; i < l->count; i++) {
        if (strcmp(l->names[i], name) == 0) return l->base + i;
    }
    return -1;
}

static int locals_add(Parser *ps, const char *name) {
    IrLocals *l = &ps->p->method.locals;
    int existing = locals_find(l, name);
    if (existing >= 0) return existing;
    if (l->count >= IR_MAX_LOCALS || strlen(name) >= IR_MAX_NAME) {
        fail(ps, "too many locals");
        return -1;
    }
    snprintf(l->names[l->count], IR_MAX_NAME, "%s", name);
    return l->base + l->count++;
}

static void add_stmt(Parser *ps, IrStmtKind kind, int slot, IrExpr *expr) {
    IrMethod *m = &ps->p->method;
    if (m->stmt_count >= IR_MAX_STMTS) {
        fail(ps, "too many statements");
        return;
    }
    IrStmt *s = &m->stmts[m->stmt_count++];
    s->kind = kind;
    s->slot = slot;
    s->expr = expr;
}

static IrExpr *parse_expr(Parser *ps);

static IrExpr *make_bin(IrBinOp op, IrExpr *lhs, IrExpr *rhs) {
    IrExpr *e = new_node(EX_BIN);
    if (!e) return NULL;
    e->u.bin.op = op;
    e->u.bin.lhs = lhs;
    e->u.bin.rhs = rhs;
    return e;
}

static IrExpr *parse_primary(Parser *ps) {
    if (ps->failed) return NULL;
    if (accept(ps, "(")) {
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return NULL;
        expect(ps, ")");
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_NUMBER) {
        IrExpr *e = new_node(EX_INT);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
        e->u.int_value = (int32_t)strtol(ps->t[ps->pos].text, NULL, 10);
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        char name[IR_MAX_NAME];
        snprintf(name, sizeof(name), "%s", ps->t[ps->pos].text);
        int slot = locals_find(&ps->p->method.locals, name);
        if (slot < 0) {
            fail(ps, "undeclared variable");
            return NULL;
        }
        IrExpr *e = new_node(EX_LOCAL);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
        e->u.slot = slot;
        ps->pos++;
        return e;
    }
    fail(ps, "expected expression");
    return NULL;
}

static IrExpr *parse_unary(Parser *ps) {
    if (ps->failed) return NULL;
    if (accept(ps, "-")) {
        IrExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        IrExpr *e = new_node(EX_NEG);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "+")) return parse_unary(ps);
    return parse_primary(ps);
}

static IrExpr *parse_mul(Parser *ps) {
    IrExpr *e = parse_unary(ps);
    while (!ps->failed) {
        IrBinOp op;
        if (accept(ps, "*")) op = OP_MUL;
        else if (accept(ps, "/")) op = OP_DIV;
        else if (accept(ps, "%")) op = OP_REM;
        else break;
        IrExpr *rhs = parse_unary(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
    }
    return e;
}

static IrExpr *parse_add(Parser *ps) {
    IrExpr *e = parse_mul(ps);
    while (!ps->failed) {
        IrBinOp op;
        if (accept(ps, "+")) op = OP_ADD;
        else if (accept(ps, "-")) op = OP_SUB;
        else break;
        IrExpr *rhs = parse_mul(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
    }
    return e;
}

static IrExpr *parse_expr(Parser *ps) {
    return parse_add(ps);
}

static int at_println(Parser *ps) {
    return tok_is(ps, ps->pos, "System") && tok_is(ps, ps->pos + 1, ".") &&
           tok_is(ps, ps->pos + 2, "out") && tok_is(ps, ps->pos + 3, ".") &&
           tok_is(ps, ps->pos + 4, "println") && tok_is(ps, ps->pos + 5, "(");
}

static void parse_stmt(Parser *ps) {
    if (accept(ps, ";")) return;

    if (at_println(ps)) {
        ps->pos += 6;
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        accept(ps, ";");
        add_stmt(ps, ST_PRINT, -1, e);
        return;
    }

    if (cur_is(ps, "return")) {
        ps->pos++;
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        add_stmt(ps, ST_RETURN, -1, e);
        return;
    }

    if (cur_is(ps, "int")) {
        ps->pos++;
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected variable name");
            return;
        }
        char name[IR_MAX_NAME];
        snprintf(name, sizeof(name), "%s", ps->t[ps->pos].text);
        ps->pos++;
        if (!accept(ps, "=")) {
            fail(ps, "expected '=' in declaration");
            return;
        }
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        int slot = locals_add(ps, name);
        if (ps->failed) return;
        add_stmt(ps, ST_DECL, slot, e);
        return;
    }

    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "=")) {
        char name[IR_MAX_NAME];
        snprintf(name, sizeof(name), "%s", ps->t[ps->pos].text);
        ps->pos += 2;
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        int slot = locals_find(&ps->p->method.locals, name);
        if (slot < 0) {
            fail(ps, "assignment to undeclared variable");
            return;
        }
        add_stmt(ps, ST_ASSIGN, slot, e);
        return;
    }

    fail(ps, "unsupported statement");
}

int parse_program(const Token *t, int n, IrProgram *p) {
    g_used = 0;
    memset(p, 0, sizeof(*p));
    Parser ps;
    ps.t = t;
    ps.n = n;
    ps.pos = 0;
    ps.p = p;
    ps.failed = 0;

    int ci = find_tok(t, n, "class", 0);
    if (ci < 0 || ci + 1 >= n || t[ci + 1].kind != TK_IDENT) {
        fprintf(stderr, "csgc: parse error: missing class name\n");
        return -1;
    }
    snprintf(p->class_name, sizeof(p->class_name), "%s", t[ci + 1].text);

    int mi = find_tok(t, n, "main", ci + 2);
    if (mi < 0) {
        fprintf(stderr, "csgc: parse error: missing main method\n");
        return -1;
    }
    snprintf(p->method.method_name, sizeof(p->method.method_name), "%s", t[mi].text);
    p->method.returns_int = tok_is(&ps, mi - 1, "int");

    ps.pos = mi + 1;
    expect(&ps, "(");
    while (ps.pos < n && !cur_is(&ps, ")")) {
        if (tok_is(&ps, ps.pos, "String")) p->method.has_string_args = 1;
        ps.pos++;
    }
    expect(&ps, ")");
    p->method.locals.base = p->method.has_string_args ? 1 : 0;

    while (ps.pos < n && !cur_is(&ps, "{")) ps.pos++;
    if (ps.pos >= n) {
        fail(&ps, "missing method body");
        return -1;
    }
    ps.pos++;

    while (ps.pos < n && !cur_is(&ps, "}") && !ps.failed) {
        int before = ps.pos;
        parse_stmt(&ps);
        if (ps.pos == before) {
            fail(&ps, "unexpected token");
            break;
        }
    }
    if (!ps.failed) expect(&ps, "}");
    return ps.failed ? -1 : 0;
}
