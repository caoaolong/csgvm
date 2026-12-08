#include "ast.h"
#include <stdlib.h>

static AstExpr **g_exprs;
static int g_expr_count;
static int g_expr_cap;

AstExpr *ast_alloc_expr(void) {
    if (g_expr_count >= g_expr_cap) {
        int cap = g_expr_cap ? g_expr_cap * 2 : 256;
        AstExpr **tmp = realloc(g_exprs, (size_t)cap * sizeof(*tmp));
        if (!tmp) return NULL;
        g_exprs = tmp;
        g_expr_cap = cap;
    }
    AstExpr *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    g_exprs[g_expr_count++] = e;
    return e;
}

static void free_expr(AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EX_STRING:
            free(e->u.string);
            break;
        case AST_EX_NAME:
            free(e->u.name.name);
            break;
        case AST_EX_CALL:
            free(e->u.call.owner);
            free(e->u.call.name);
            free(e->u.call.desc);
            free(e->u.call.args);
            break;
        case AST_EX_FIELD:
            free(e->u.field.name);
            break;
        default:
            break;
    }
}

static void free_stmt(AstStmt *s);

static void free_block(AstBlock *b) {
    if (!b) return;
    for (int i = 0; i < b->count; i++) free_stmt(&b->items[i]);
    free(b->items);
    b->items = NULL;
    b->count = 0;
}

static void free_stmt(AstStmt *s) {
    if (!s) return;
    free(s->name);
    s->name = NULL;
    free_block(&s->then_block);
    free_block(&s->else_block);
    if (s->kind == AST_ST_FOR) {
        if (s->for_init) {
            free_stmt(s->for_init);
            free(s->for_init);
            s->for_init = NULL;
        }
        if (s->for_update) {
            free_stmt(s->for_update);
            free(s->for_update);
            s->for_update = NULL;
        }
        free_block(&s->for_body);
    }
}

static void free_method(AstMethod *m) {
    if (!m) return;
    free(m->name);
    for (int i = 0; i < m->param_count; i++) free(m->params[i].name);
    free(m->params);
    free_block(&m->body);
}

void ast_free(AstProgram *program) {
    if (!program) return;
    for (int i = 0; i < g_expr_count; i++) free_expr(g_exprs[i]);
    free(g_exprs);
    g_exprs = NULL;
    g_expr_count = 0;
    g_expr_cap = 0;

    if (program->fields) {
        for (int i = 0; i < program->field_count; i++) {
            free(program->fields[i].name);
            /* init 表达式由 g_exprs 统一释放 */
        }
        free(program->fields);
    }
    if (program->methods) {
        for (int i = 0; i < program->method_count; i++) free_method(&program->methods[i]);
        free(program->methods);
    }
    free(program->class_name);
    program->class_name = NULL;
    program->fields = NULL;
    program->field_count = 0;
    program->methods = NULL;
    program->method_count = 0;
}
