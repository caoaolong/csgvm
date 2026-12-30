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

static void free_stmt(AstStmt *s);
static void free_method(AstMethod *m);
static void free_class_body(AstClass *cl);

static void free_expr(AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EX_STRING:
            free(e->u.string);
            break;
        case AST_EX_NAME:
            free(e->u.name.name);
            free(e->u.name.owner);
            break;
        case AST_EX_CALL:
            free(e->u.call.owner);
            free(e->u.call.decl_owner);
            free(e->u.call.name);
            free(e->u.call.desc);
            free(e->u.call.type_args);
            free(e->u.call.args);
            break;
        case AST_EX_FIELD:
            free(e->u.field.name);
            free(e->u.field.decl_owner);
            free(e->u.field.desc);
            break;
        case AST_EX_CLASS_LIT:
            free(e->u.class_lit.binary_name);
            break;
        case AST_EX_IFACE_SUPER:
            free(e->u.iface_super);
            break;
        case AST_EX_NEW_OBJECT:
            free(e->u.new_object.anon_name);
            free(e->u.new_object.anon_base);
            free(e->u.new_object.cls);
            free(e->u.new_object.desc);
            free(e->u.new_object.args);
            break;
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST:
            free(e->u.typeop.type_name);
            free(e->u.typeop.pattern_name);
            break;
        case AST_EX_ARRAY_INIT:
            free(e->u.array_init.items);
            break;
        case AST_EX_SWITCH:
            if (e->u.switch_expr.stmt) {
                free_stmt(e->u.switch_expr.stmt);
                free(e->u.switch_expr.stmt);
                e->u.switch_expr.stmt = NULL;
            }
            break;
        case AST_EX_LAMBDA: {
            for (int i = 0; i < e->u.lambda.param_count; i++) {
                free(e->u.lambda.param_names[i]);
            }
            free(e->u.lambda.param_names);
            free(e->u.lambda.param_types);
            free(e->u.lambda.body_items);
            free(e->u.lambda.sam_name);
            free(e->u.lambda.sam_desc);
            free(e->u.lambda.inst_desc);
            for (int i = 0; i < e->u.lambda.cap_count; i++) {
                free(e->u.lambda.cap_names[i]);
            }
            free(e->u.lambda.cap_names);
            free(e->u.lambda.cap_types);
            free(e->u.lambda.impl_name);
            break;
        }
        case AST_EX_METHOD_REF:
            free(e->u.method_ref.type_name);
            free(e->u.method_ref.name);
            free(e->u.method_ref.sam_name);
            free(e->u.method_ref.sam_desc);
            free(e->u.method_ref.inst_desc);
            free(e->u.method_ref.impl_owner);
            free(e->u.method_ref.impl_name);
            free(e->u.method_ref.impl_desc);
            break;
        default:
            break;
    }
}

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
    free(s->field_owner);
    free(s->field_desc);
    free(s->ctor_owner);
    free(s->ctor_desc);
    free(s->args);
    free(s->label);
    free(s->local_class_name);
    s->local_class_name = NULL;
    s->label = NULL;
    s->name = NULL;
    s->field_owner = NULL;
    s->field_desc = NULL;
    s->ctor_owner = NULL;
    s->ctor_desc = NULL;
    s->args = NULL;
    if (s->kind == AST_ST_LABEL && s->labeled_stmt) {
        free_stmt(s->labeled_stmt);
        free(s->labeled_stmt);
        s->labeled_stmt = NULL;
    }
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
    if (s->kind == AST_ST_SWITCH && s->cases) {
        for (int i = 0; i < s->case_count; i++) {
            free(s->cases[i].labels);
            free(s->cases[i].label_values);
            free_block(&s->cases[i].body);
        }
        free(s->cases);
        s->cases = NULL;
        s->case_count = 0;
    }
    if (s->kind == AST_ST_TRY) {
        free_block(&s->try_block);
        if (s->resources) {
            for (int i = 0; i < s->resource_count; i++) {
                free(s->resources[i].var_name);
            }
            free(s->resources);
            s->resources = NULL;
            s->resource_count = 0;
        }
        if (s->catches) {
            for (int i = 0; i < s->catch_count; i++) {
                for (int j = 0; j < s->catches[i].type_count; j++) {
                    free(s->catches[i].type_names[j]);
                }
                free(s->catches[i].type_names);
                free(s->catches[i].var_name);
                free_block(&s->catches[i].body);
            }
            free(s->catches);
        }
        s->catches = NULL;
        s->catch_count = 0;
        if (s->has_finally) free_block(&s->finally_block);
        s->has_finally = 0;
    }
}

static void free_method(AstMethod *m) {
    if (!m) return;
    free(m->name);
    free(m->type_params);
    free(m->annotations);
    for (int i = 0; i < m->param_count; i++) {
        free(m->params[i].name);
        free(m->params[i].annotations);
    }
    free(m->params);
    for (int i = 0; i < m->throws_count; i++) free(m->throws_names[i]);
    free(m->throws_names);
    free_block(&m->body);
}

static void free_class_body(AstClass *cl) {
    if (!cl) return;
    for (int i = 0; i < cl->field_count; i++) {
        free(cl->fields[i].name);
        free(cl->fields[i].annotations);
        /* init 表达式由 g_exprs 统一释放 */
    }
    free(cl->fields);
    for (int i = 0; i < cl->method_count; i++) free_method(&cl->methods[i]);
    free(cl->methods);
    for (int i = 0; i < cl->iface_count; i++) free(cl->ifaces[i]);
    free(cl->ifaces);
    for (int i = 0; i < cl->permit_count; i++) free(cl->permit_names[i]);
    free(cl->permit_names);
    for (int i = 0; i < cl->record_param_count; i++) {
        free(cl->record_params[i].name);
        free(cl->record_params[i].annotations);
    }
    free(cl->record_params);
    free(cl->type_params);
    free(cl->annotations);
    free(cl->outer_name);
    for (int i = 0; i < cl->capture_count; i++) free(cl->capture_names[i]);
    free(cl->capture_names);
    for (int i = 0; i < cl->nested_count; i++) {
        free_class_body(&cl->nested[i]);
        free(cl->nested[i].name);
        free(cl->nested[i].super_name);
    }
    free(cl->nested);
    cl->fields = NULL;
    cl->methods = NULL;
    cl->ifaces = NULL;
    cl->permit_names = NULL;
    cl->record_params = NULL;
    cl->nested = NULL;
}

void ast_free(AstProgram *program) {
    if (!program) return;
    free(program->pkg);
    program->pkg = NULL;
    for (int i = 0; i < program->import_count; i++) free(program->imports[i].name);
    free(program->imports);
    program->imports = NULL;
    program->import_count = 0;
    for (int i = 0; i < g_expr_count; i++) free_expr(g_exprs[i]);
    free(g_exprs);
    g_exprs = NULL;
    g_expr_count = 0;
    g_expr_cap = 0;

    for (int c = 0; c < program->class_count; c++) {
        AstClass *cl = &program->classes[c];
        free_class_body(cl);
        free(cl->name);
        free(cl->super_name);
    }
    free(program->classes);
    program->classes = NULL;
    program->class_count = 0;

    for (int i = 0; i < program->sema_string_count; i++)
        free(program->sema_strings[i]);
    free(program->sema_strings);
    program->sema_strings = NULL;
    program->sema_string_count = 0;
    program->sema_string_cap = 0;
}
