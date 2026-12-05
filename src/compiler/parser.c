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
    IrMethod *method;
    int failed;
} Parser;

static void parse_stmt(Parser *ps, IrStmt *out);
static IrBlock parse_block(Parser *ps);
static IrExpr *parse_expr(Parser *ps);
static int parse_type(Parser *ps, IrType *out);
static IrExpr *make_cmp(IrCmpOp op, IrExpr *lhs, IrExpr *rhs);
static void parse_for(Parser *ps, IrStmt *out);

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

static int accept2(Parser *ps, const char *a, const char *b) {
    if (!tok_is(ps, ps->pos, a) || !tok_is(ps, ps->pos + 1, b)) return 0;
    ps->pos += 2;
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

static int locals_add(Parser *ps, const char *name, IrType type) {
    IrLocals *l = &ps->method->locals;
    int existing = locals_find(l, name);
    if (existing >= 0) return existing;
    if (l->count >= IR_MAX_LOCALS || strlen(name) >= IR_MAX_NAME) {
        fail(ps, "too many locals");
        return -1;
    }
    snprintf(l->names[l->count], IR_MAX_NAME, "%s", name);
    l->types[l->count] = type;
    return l->base + l->count++;
}

static void decode_string(const char *tok, char *out, size_t cap) {
    const char *p = tok;
    if (*p == '"') p++;
    size_t k = 0;
    while (*p && k + 1 < cap) {
        if (*p == '"') break;
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
                case 'n': out[k++] = '\n'; break;
                case 't': out[k++] = '\t'; break;
                case 'r': out[k++] = '\r'; break;
                default: out[k++] = *p; break;
            }
            p++;
        } else {
            out[k++] = *p++;
        }
    }
    out[k] = 0;
}

static IrExpr *make_bin(IrBinOp op, IrExpr *lhs, IrExpr *rhs) {
    IrExpr *e = new_node(EX_BIN);
    if (!e) return NULL;
    e->u.bin.op = op;
    e->u.bin.lhs = lhs;
    e->u.bin.rhs = rhs;
    return e;
}

static IrExpr *make_cmp(IrCmpOp op, IrExpr *lhs, IrExpr *rhs) {
    IrExpr *e = new_node(EX_CMP);
    if (!e) return NULL;
    e->u.cmp.op = op;
    e->u.cmp.lhs = lhs;
    e->u.cmp.rhs = rhs;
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
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_LITERAL &&
        ps->t[ps->pos].text[0] == '"') {
        IrExpr *e = new_node(EX_STRING);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
        decode_string(ps->t[ps->pos].text, e->u.string, IR_MAX_TEXT);
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_NUMBER) {
        IrExpr *e = new_node(EX_INT);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
        e->u.int_value = (int32_t)strtol(ps->t[ps->pos].text, NULL, 10);
        ps->pos++;
        return e;
    }
    if (cur_is(ps, "true") || cur_is(ps, "false")) {
        IrExpr *e = new_node(EX_BOOL);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
        e->u.int_value = cur_is(ps, "true") ? 1 : 0;
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        char name[IR_MAX_NAME];
        snprintf(name, sizeof(name), "%s", ps->t[ps->pos].text);

        if (tok_is(ps, ps->pos + 1, "(")) {
            ps->pos += 2;
            IrExpr *e = new_node(EX_CALL);
            if (!e) { fail(ps, "too many AST nodes"); return NULL; }
            snprintf(e->u.call.name, IR_MAX_NAME, "%s", name);
            e->u.call.args = NULL;
            e->u.call.arg_count = 0;
            int cap = 0;
            while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
                IrExpr *arg = parse_expr(ps);
                if (!arg) return NULL;
                if (e->u.call.arg_count >= cap) {
                    cap = cap ? cap * 2 : 4;
                    IrExpr **tmp = realloc(e->u.call.args, (size_t)cap * sizeof(IrExpr *));
                    if (!tmp) { fail(ps, "out of memory"); return NULL; }
                    e->u.call.args = tmp;
                }
                e->u.call.args[e->u.call.arg_count++] = arg;
                if (!accept(ps, ",")) break;
            }
            expect(ps, ")");
            return e;
        }

        int slot = locals_find(&ps->method->locals, name);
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
    if (accept(ps, "!")) {
        IrExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        IrExpr *e = new_node(EX_NOT);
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

static IrExpr *parse_cmp(Parser *ps) {
    IrExpr *e = parse_add(ps);
    while (!ps->failed) {
        IrCmpOp op;
        if (accept2(ps, "<", "=")) op = CMP_LE;
        else if (accept2(ps, ">", "=")) op = CMP_GE;
        else if (accept2(ps, "=", "=")) op = CMP_EQ;
        else if (accept2(ps, "!", "=")) op = CMP_NE;
        else if (accept(ps, "<")) op = CMP_LT;
        else if (accept(ps, ">")) op = CMP_GT;
        else break;
        IrExpr *rhs = parse_add(ps);
        if (!rhs) return NULL;
        e = make_cmp(op, e, rhs);
        if (!e) { fail(ps, "too many AST nodes"); return NULL; }
    }
    return e;
}

static IrExpr *parse_logic_and(Parser *ps) {
    IrExpr *e = parse_cmp(ps);
    while (!ps->failed) {
        IrLogicOp op;
        if (accept2(ps, "&", "&")) op = LOGI_AND;
        else break;
        IrExpr *rhs = parse_cmp(ps);
        if (!rhs) return NULL;
        IrExpr *n = new_node(EX_LOGIC);
        if (!n) { fail(ps, "too many AST nodes"); return NULL; }
        n->u.logic.op = op;
        n->u.logic.lhs = e;
        n->u.logic.rhs = rhs;
        e = n;
    }
    return e;
}

static IrExpr *parse_logic_or(Parser *ps) {
    IrExpr *e = parse_logic_and(ps);
    while (!ps->failed) {
        IrLogicOp op;
        if (accept2(ps, "|", "|")) op = LOGI_OR;
        else break;
        IrExpr *rhs = parse_logic_and(ps);
        if (!rhs) return NULL;
        IrExpr *n = new_node(EX_LOGIC);
        if (!n) { fail(ps, "too many AST nodes"); return NULL; }
        n->u.logic.op = op;
        n->u.logic.lhs = e;
        n->u.logic.rhs = rhs;
        e = n;
    }
    return e;
}

static IrExpr *parse_expr(Parser *ps) {
    return parse_logic_or(ps);
}

static int at_println(Parser *ps) {
    return tok_is(ps, ps->pos, "System") && tok_is(ps, ps->pos + 1, ".") &&
           tok_is(ps, ps->pos + 2, "out") && tok_is(ps, ps->pos + 3, ".") &&
           tok_is(ps, ps->pos + 4, "println") && tok_is(ps, ps->pos + 5, "(");
}

static void parse_stmt(Parser *ps, IrStmt *out) {
    memset(out, 0, sizeof(*out));
    out->slot = -1;

    if (at_println(ps)) {
        ps->pos += 6;
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        accept(ps, ";");
        out->kind = ST_PRINT;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "return")) {
        ps->pos++;
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = ST_RETURN;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "if")) {
        ps->pos++;
        expect(ps, "(");
        IrExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = ST_IF;
        out->expr = cond;
        out->then_block = parse_block(ps);
        if (ps->failed) return;
        if (accept(ps, "else")) {
            if (cur_is(ps, "if")) {
                IrStmt nested;
                parse_stmt(ps, &nested);
                if (ps->failed) return;
                out->else_block.items = malloc(sizeof(IrStmt));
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

    if (cur_is(ps, "while")) {
        ps->pos++;
        expect(ps, "(");
        IrExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = ST_WHILE;
        out->expr = cond;
        out->then_block = parse_block(ps);
        return;
    }

    if (cur_is(ps, "for")) {
        parse_for(ps, out);
        return;
    }

    if (cur_is(ps, "boolean")) {
        ps->pos++;
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected variable name");
            return;
        }
        char name[IR_MAX_NAME];
        snprintf(name, sizeof(name), "%s", ps->t[ps->pos].text);
        ps->pos++;
        if (!accept(ps, "=")) { fail(ps, "expected '=' in declaration"); return; }
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        int slot = locals_add(ps, name, TY_BOOL);
        if (ps->failed) return;
        out->kind = ST_DECL;
        out->slot = slot;
        out->expr = e;
        return;
    }

    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "(")) {
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = ST_EXPR;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "int") || (cur_is(ps, "String") && !tok_is(ps, ps->pos + 1, "["))) {
        IrType type;
        if (!parse_type(ps, &type)) {
            fail(ps, "expected variable type");
            return;
        }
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
        int slot = locals_add(ps, name, type);
        if (ps->failed) return;
        out->kind = ST_DECL;
        out->slot = slot;
        out->expr = e;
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
        int slot = locals_find(&ps->method->locals, name);
        if (slot < 0) {
            fail(ps, "assignment to undeclared variable");
            return;
        }
        out->kind = ST_ASSIGN;
        out->slot = slot;
        out->expr = e;
        return;
    }

    fail(ps, "unsupported statement");
}

static void block_append(IrBlock *b, IrStmt *s) {
    IrStmt *tmp = realloc(b->items, (size_t)(b->count + 1) * sizeof(IrStmt));
    if (!tmp) return;
    b->items = tmp;
    b->items[b->count++] = *s;
}

static void parse_for(Parser *ps, IrStmt *out) {
    ps->pos++;                 /* for */
    expect(ps, "(");

    IrBlock pre = {0};
    IrStmt init_stmt;
    memset(&init_stmt, 0, sizeof(init_stmt));
    if (!cur_is(ps, ";")) {
        parse_stmt(ps, &init_stmt);
        if (ps->failed) return;
        block_append(&pre, &init_stmt);
    } else {
        ps->pos++;
    }

    IrExpr *cond = NULL;
    if (!cur_is(ps, ";")) {
        cond = parse_expr(ps);
        if (ps->failed) return;
    } else {
        cond = new_node(EX_BOOL);
        if (cond) cond->u.int_value = 1;
    }
    expect(ps, ";");

    IrBlock update = {0};
    if (!cur_is(ps, ")")) {
        IrStmt upd;
        memset(&upd, 0, sizeof(upd));
        upd.slot = -1;
        /* 更新表达式只能是赋值或调用，复用 parse_stmt */
        parse_stmt(ps, &upd);
        if (ps->failed) return;
        block_append(&update, &upd);
    }
    expect(ps, ")");

    IrBlock body = parse_block(ps);
    if (ps->failed) return;

    IrStmt loop;
    memset(&loop, 0, sizeof(loop));
    loop.slot = -1;
    loop.kind = ST_WHILE;
    loop.expr = cond;
    if (update.items) block_append(&body, &update.items[0]);
    loop.then_block = body;

    block_append(&pre, &loop);
    out->kind = ST_BLOCK;
    out->expr = NULL;
    out->then_block = pre;
}

static IrBlock parse_block(Parser *ps) {
    IrBlock b;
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
        IrStmt s;
        parse_stmt(ps, &s);
        if (ps->failed) break;
        if (ps->pos == before) {
            fail(ps, "unexpected token");
            break;
        }
        if (b.count >= cap) {
            cap = cap ? cap * 2 : 8;
            IrStmt *tmp = realloc(b.items, (size_t)cap * sizeof(IrStmt));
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

static int skip_modifiers(Parser *ps) {
    int any = 0;
    while (cur_is(ps, "public") || cur_is(ps, "private") ||
           cur_is(ps, "protected") || cur_is(ps, "static") ||
           cur_is(ps, "final")) {
        ps->pos++;
        any = 1;
    }
    return any;
}

static int parse_type(Parser *ps, IrType *out) {
    if (accept(ps, "int")) { *out = TY_INT; return 1; }
    if (accept(ps, "boolean")) { *out = TY_BOOL; return 1; }
    if (accept(ps, "void")) { *out = TY_VOID; return 1; }
    if (accept(ps, "String")) {
        if (accept(ps, "[")) {
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
            *out = TY_STRING_ARRAY;
        } else {
            *out = TY_STRING;
        }
        return 1;
    }
    return 0;
}

static void parse_params(Parser *ps, IrMethod *m) {
    if (!accept(ps, "(")) { fail(ps, "expected '('"); return; }
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
        IrType type;
        if (!parse_type(ps, &type)) {
            fail(ps, "expected parameter type");
            return;
        }
        if (type == TY_VOID) { fail(ps, "void parameter"); return; }
        if (m->param_count >= IR_MAX_PARAMS) { fail(ps, "too many parameters"); return; }
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected parameter name");
            return;
        }
        snprintf(m->params[m->param_count].name, IR_MAX_NAME, "%s", ps->t[ps->pos].text);
        m->params[m->param_count].type = type;
        m->param_count++;
        ps->pos++;
        if (!accept(ps, ",")) break;
    }
    expect(ps, ")");
}

int parse_program(const Token *t, int n, IrProgram *p) {
    g_used = 0;
    memset(p, 0, sizeof(*p));
    Parser ps;
    ps.t = t;
    ps.n = n;
    ps.pos = 0;
    ps.p = p;
    ps.method = NULL;
    ps.failed = 0;

    int ci = find_tok(t, n, "class", 0);
    if (ci < 0 || ci + 1 >= n || t[ci + 1].kind != TK_IDENT) {
        fprintf(stderr, "csgc: parse error: missing class name\n");
        return -1;
    }
    snprintf(p->class_name, sizeof(p->class_name), "%s", t[ci + 1].text);

    int cb = find_tok(t, n, "{", ci + 2);
    if (cb < 0) {
        fprintf(stderr, "csgc: parse error: missing class body\n");
        return -1;
    }
    ps.pos = cb + 1;

    while (!ps.failed && ps.pos < n && !cur_is(&ps, "}")) {
        int before = ps.pos;
        skip_modifiers(&ps);
        IrType ret;
        if (!parse_type(&ps, &ret)) {
            if (ps.failed) break;
            ps.pos = before + 1;
            continue;
        }
        if (ps.pos >= n || ps.t[ps.pos].kind != TK_IDENT) {
            ps.pos = before + 1;
            continue;
        }

        char name[IR_MAX_NAME];
        snprintf(name, sizeof(name), "%s", ps.t[ps.pos].text);
        ps.pos++;

        if (p->method_count >= IR_MAX_METHODS) {
            fail(&ps, "too many methods");
            break;
        }
        IrMethod *m = &p->methods[p->method_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, IR_MAX_NAME, "%s", name);
        m->return_type = ret;

        parse_params(&ps, m);
        if (ps.failed) break;

        m->locals.base = 0;
        m->locals.count = m->param_count;
        for (int i = 0; i < m->param_count; i++) {
            snprintf(m->locals.names[i], IR_MAX_NAME, "%s", m->params[i].name);
            m->locals.types[i] = m->params[i].type;
        }

        ps.method = m;
        IrBlock body = parse_block(&ps);
        if (!ps.failed) {
            if (body.count > IR_MAX_STMTS) {
                fail(&ps, "too many statements");
            } else if (body.count > 0) {
                memcpy(m->stmts, body.items, (size_t)body.count * sizeof(IrStmt));
                m->stmt_count = body.count;
            }
        }
        free(body.items);
    }

    if (!ps.failed) expect(&ps, "}");
    return ps.failed ? -1 : 0;
}
