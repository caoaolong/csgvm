#include "parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static IrExpr *new_node(IrExprKind kind) {
    IrExpr *e = ir_alloc_expr();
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
    IrProgram *p;
    IrMethod *method;
    int *marks;      /* locals.count at each enclosing block entry */
    int mark_count;
    int mark_cap;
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

/* 反向扫描：内层作用域的同名变量优先，实现遮蔽语义 */
static int locals_find(IrLocals *l, const char *name) {
    for (int i = l->count - 1; i >= 0; i--) {
        if (strcmp(l->names[i], name) == 0) return l->base + i;
    }
    return -1;
}

/* 当前作用域的起始下标：由作用域栈顶给出 */
static int scope_start(const Parser *ps) {
    int m = ps->mark_count;
    return m > 0 ? ps->marks[m - 1] : 0;
}

static int scope_push(Parser *ps, int mark) {
    if (ps->mark_count >= ps->mark_cap) {
        int cap = ps->mark_cap ? ps->mark_cap * 2 : 16;
        int *tmp = realloc(ps->marks, (size_t)cap * sizeof(*tmp));
        if (!tmp) return -1;
        ps->marks = tmp;
        ps->mark_cap = cap;
    }
    ps->marks[ps->mark_count++] = mark;
    return 0;
}

static void scope_pop(Parser *ps) {
    if (ps->mark_count <= 0) return;
    ps->method->locals.count = ps->marks[--ps->mark_count];
}

static int locals_add(Parser *ps, const char *name, IrType type) {
    IrLocals *l = &ps->method->locals;
    int from = scope_start(ps);
    for (int i = from; i < l->count; i++) {
        if (strcmp(l->names[i], name) == 0) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "variable '%s' is already defined in this scope", name);
            fail(ps, msg);
            return -1;
        }
    }
    if (l->count >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        char **names = realloc(l->names, (size_t)cap * sizeof(*names));
        if (!names) { fail(ps, "out of memory"); return -1; }
        l->names = names;
        IrType *types = realloc(l->types, (size_t)cap * sizeof(*types));
        if (!types) { fail(ps, "out of memory"); return -1; }
        l->types = types;
        for (int i = l->cap; i < cap; i++) l->names[i] = NULL;
        l->cap = cap;
    }
    free(l->names[l->count]);
    l->names[l->count] = dup_text(name);
    if (!l->names[l->count]) { fail(ps, "out of memory"); return -1; }
    l->types[l->count] = type;
    l->count++;
    if (l->count > l->max_count) l->max_count = l->count;
    return l->base + l->count - 1;
}

static char *decode_string(const char *tok) {
    const char *p = tok;
    if (!p) return NULL;
    if (*p == '"') p++;
    size_t cap = strlen(p) + 1;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t k = 0;
    while (*p && k + 1 < cap) {
        if (*p == '"') break;
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
                case 'n': out[k++] = '\n'; break;
                case 't': out[k++] = '\t'; break;
                case 'r': out[k++] = '\r'; break;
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
    if (cur_is(ps, "new")) {
        ps->pos++;
        /* 这里只认元素类型（不带 []），数组的 [] 由下面的创建语法消费 */
        IrType elem = TY_VOID;
        if (accept(ps, "int")) elem = TY_INT;
        else if (accept(ps, "String")) elem = TY_STRING;
        else {
            fail(ps, "array element type must be int or String");
            return NULL;
        }
        if (!accept(ps, "[")) {
            fail(ps, "expected '[' in array creation");
            return NULL;
        }
        IrExpr *size = parse_expr(ps);
        if (ps->failed) return NULL;
        if (!accept(ps, "]")) {
            fail(ps, "expected ']' after array size");
            return NULL;
        }
        IrExpr *e = new_node(EX_NEW_ARRAY);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.new_array.elem_type = elem;
        e->u.new_array.size = size;
        return e;
    }
    if (accept(ps, "(")) {
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return NULL;
        expect(ps, ")");
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_LITERAL &&
        ps->t[ps->pos].text[0] == '"') {
        IrExpr *e = new_node(EX_STRING);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.string = decode_string(ps->t[ps->pos].text);
        if (!e->u.string) { fail(ps, "out of memory"); return NULL; }
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_NUMBER) {
        IrExpr *e = new_node(EX_INT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.int_value = (int32_t)strtol(ps->t[ps->pos].text, NULL, 10);
        ps->pos++;
        return e;
    }
    if (cur_is(ps, "true") || cur_is(ps, "false")) {
        IrExpr *e = new_node(EX_BOOL);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.int_value = cur_is(ps, "true") ? 1 : 0;
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        const char *name = ps->t[ps->pos].text;

        if (tok_is(ps, ps->pos + 1, "(")) {
            ps->pos += 2;
            IrExpr *e = new_node(EX_CALL);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            e->u.call.name = dup_text(name);
            if (!e->u.call.name) { fail(ps, "out of memory"); return NULL; }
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
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.slot = slot;
        int idx = slot - ps->method->locals.base;
        e->local_type = (idx >= 0 && idx < ps->method->locals.count)
                            ? ps->method->locals.types[idx]
                            : TY_INT;
        ps->pos++;
        return e;
    }
    fail(ps, "expected expression");
    return NULL;
}

/* 后缀：a[i] 取元素、a.length 取长度，可叠加（a[i] 的结果不能再取下标，
   类型检查留给 codegen） */
static IrExpr *parse_postfix(Parser *ps) {
    IrExpr *e = parse_primary(ps);
    while (!ps->failed && e) {
        if (accept(ps, "[")) {
            IrExpr *index = parse_expr(ps);
            if (ps->failed) return NULL;
            if (!accept(ps, "]")) {
                fail(ps, "expected ']'");
                return NULL;
            }
            IrExpr *n = new_node(EX_ARRAY_LOAD);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->u.at.array = e;
            n->u.at.index = index;
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "length")) {
            ps->pos += 2;
            IrExpr *n = new_node(EX_ARRAY_LENGTH);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->u.operand = e;
            e = n;
        } else {
            break;
        }
    }
    return e;
}

static IrExpr *parse_unary(Parser *ps) {
    if (ps->failed) return NULL;
    if (accept(ps, "-")) {
        IrExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        IrExpr *e = new_node(EX_NEG);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "!")) {
        IrExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        IrExpr *e = new_node(EX_NOT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "+")) return parse_unary(ps);
    return parse_postfix(ps);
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
        if (!e) { fail(ps, "out of memory"); return NULL; }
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
        if (!e) { fail(ps, "out of memory"); return NULL; }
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
        if (!e) { fail(ps, "out of memory"); return NULL; }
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
        if (!n) { fail(ps, "out of memory"); return NULL; }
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
        if (!n) { fail(ps, "out of memory"); return NULL; }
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

    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "(")) {
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = ST_EXPR;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "int") || cur_is(ps, "boolean") || cur_is(ps, "String")) {
        IrType type;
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
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        int slot = locals_add(ps, name, type);
        if (ps->failed) return;
        out->kind = ST_DECL;
        out->slot = slot;
        out->type = type;
        out->expr = e;
        return;
    }

    /* a[i] = v：先把数组变量取成 EX_LOCAL，再带上下标与右值 */
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "[")) {
        const char *name = ps->t[ps->pos].text;
        int slot = locals_find(&ps->method->locals, name);
        if (slot < 0) {
            fail(ps, "assignment to undeclared variable");
            return;
        }
        int idx = slot - ps->method->locals.base;
        IrType arr_type = (idx >= 0 && idx < ps->method->locals.count)
                              ? ps->method->locals.types[idx]
                              : TY_INT;
        if (!ir_is_array(arr_type)) {
            fail(ps, "subscripted value is not an array");
            return;
        }
        IrExpr *arr = new_node(EX_LOCAL);
        if (!arr) { fail(ps, "out of memory"); return; }
        arr->u.slot = slot;
        arr->local_type = arr_type;

        ps->pos += 2;              /* 标识符 + '[' */
        IrExpr *index = parse_expr(ps);
        if (ps->failed) return;
        if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
        if (!accept(ps, "=")) { fail(ps, "expected '=' in array assignment"); return; }
        IrExpr *value = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");

        out->kind = ST_ARRAY_STORE;
        out->slot = slot;
        out->type = ir_element_type(arr_type);
        out->array = arr;
        out->index = index;
        out->expr = value;
        return;
    }

    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "=")) {
        const char *name = ps->t[ps->pos].text;
        int slot = locals_find(&ps->method->locals, name);
        if (slot < 0) {
            fail(ps, "assignment to undeclared variable");
            return;
        }
        ps->pos += 2;
        IrExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = ST_ASSIGN;
        out->slot = slot;
        out->type = ps->method->locals.types[slot - ps->method->locals.base];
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

static void block_append(IrBlock *b, IrStmt *s) {
    IrStmt *tmp = realloc(b->items, (size_t)(b->count + 1) * sizeof(IrStmt));
    if (!tmp) return;
    b->items = tmp;
    b->items[b->count++] = *s;
}

static void parse_for(Parser *ps, IrStmt *out) {
    ps->pos++;                 /* for */
    expect(ps, "(");
    if (ps->failed) return;

    /* for 自带一层作用域：循环变量在循环结束后不可见 */
    int mark = ps->method->locals.count;
    if (scope_push(ps, mark) != 0) {
        fail(ps, "out of memory");
        return;
    }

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
    if (update.items) free(update.items);
    scope_pop(ps);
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

    int mark = ps->method->locals.count;
    if (scope_push(ps, mark) != 0) {
        fail(ps, "out of memory");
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
    scope_pop(ps);
    return b;
}

/* 跳过访问、静态修饰符 */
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
    if (accept(ps, "int")) {
        if (accept(ps, "[")) {
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return 0; }
            *out = TY_INT_ARRAY;
        } else {
            *out = TY_INT;
        }
        return 1;
    }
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
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected parameter name");
            return;
        }
        IrParam *params = realloc(m->params, (size_t)(m->param_count + 1) * sizeof(*params));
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

int parse_program(const Token *t, int n, const char *src_name, IrProgram *p) {
    memset(p, 0, sizeof(*p));
    p->src_name = src_name ? src_name : "<input>";
    Parser ps;
    ps.t = t;
    ps.n = n;
    ps.pos = 0;
    ps.src_name = p->src_name;
    ps.p = p;
    ps.method = NULL;
    ps.marks = NULL;
    ps.mark_count = 0;
    ps.mark_cap = 0;
    ps.failed = 0;

    int ci = find_tok(t, n, "class", 0);
    if (ci < 0 || ci + 1 >= n || t[ci + 1].kind != TK_IDENT) {
        int line = ci >= 0 && ci < n ? t[ci].line : (n > 0 ? t[n - 1].line : 1);
        int col = ci >= 0 && ci < n ? t[ci].col : 1;
        fail_at(&ps, line, col, "missing class declaration");
        return -1;
    }
    p->class_name = dup_text(t[ci + 1].text);
    if (!p->class_name) return -1;

    int cb = find_tok(t, n, "{", ci + 2);
    if (cb < 0) {
        fail_at(&ps, t[ci].line, t[ci].col, "missing class body");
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

        const char *name = ps.t[ps.pos].text;
        int name_line = ps.t[ps.pos].line;
        int name_col = ps.t[ps.pos].col;
        ps.pos++;

        IrMethod *methods = realloc(p->methods,
                                    (size_t)(p->method_count + 1) * sizeof(*methods));
        if (!methods) {
            fail(&ps, "out of memory");
            break;
        }
        p->methods = methods;
        IrMethod *m = &p->methods[p->method_count++];
        memset(m, 0, sizeof(*m));
        m->name = dup_text(name);
        if (!m->name) {
            fail(&ps, "out of memory");
            break;
        }
        m->line = name_line;
        m->col = name_col;
        m->return_type = ret;

        parse_params(&ps, m);
        if (ps.failed) break;

        m->locals.base = 0;
        m->locals.count = m->param_count;
        m->locals.max_count = m->param_count;
        m->locals.cap = m->param_count;
        if (m->param_count > 0) {
            m->locals.names = calloc((size_t)m->param_count, sizeof(char *));
            m->locals.types = calloc((size_t)m->param_count, sizeof(IrType));
            if (!m->locals.names || !m->locals.types) {
                fail(&ps, "out of memory");
                break;
            }
            for (int i = 0; i < m->param_count; i++) {
                m->locals.names[i] = dup_text(m->params[i].name);
                m->locals.types[i] = m->params[i].type;
            }
        }

        ps.method = m;
        IrBlock body = parse_block(&ps);
        if (!ps.failed && body.count > 0) {
            m->stmts = body.items;   /* 直接接管所有权，避免逐字节拷贝 */
            m->stmt_count = body.count;
            body.items = NULL;
        }
        free(body.items);
    }

    if (!ps.failed) expect(&ps, "}");
    free(ps.marks);
    return ps.failed ? -1 : 0;
}
