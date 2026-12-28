#include "ir.h"
#include <stdlib.h>
#include <string.h>

static IrExpr **g_exprs;
static int g_expr_count;
static int g_expr_cap;

IrExpr *ir_alloc_expr(void) {
    if (g_expr_count >= g_expr_cap) {
        int cap = g_expr_cap ? g_expr_cap * 2 : 256;
        IrExpr **tmp = realloc(g_exprs, (size_t)cap * sizeof(*tmp));
        if (!tmp) return NULL;
        g_exprs = tmp;
        g_expr_cap = cap;
    }
    IrExpr *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    g_exprs[g_expr_count++] = e;
    return e;
}

static void free_expr(IrExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EX_STRING:
        case EX_CLASS_LIT:
            free(e->u.string);
            break;
        case EX_CALL:
            free(e->u.call.owner);
            free(e->u.call.decl_owner);
            free(e->u.call.name);
            free(e->u.call.desc);
            free(e->u.call.varargs_elem_cls);
            free(e->u.call.checked_return_cls);
            free(e->u.call.args);
            break;
        case EX_STATIC:
        case EX_FIELD:
            free(e->u.field.name);
            free(e->u.field.owner);
            free(e->u.field.desc);
            free(e->u.field.checkcast_cls);
            break;
        case EX_NEW:
            free(e->u.new_object.cls);
            free(e->u.new_object.desc);
            free(e->u.new_object.varargs_elem_cls);
            free(e->u.new_object.args);
            break;
        case EX_CONCAT:
            free(e->u.concat.parts);
            break;
        case EX_LAMBDA:
            free(e->u.lambda.iface);
            free(e->u.lambda.sam_name);
            free(e->u.lambda.sam_desc);
            free(e->u.lambda.inst_desc);
            free(e->u.lambda.impl_owner);
            free(e->u.lambda.impl_name);
            free(e->u.lambda.impl_desc);
            free(e->u.lambda.captures);
            if (e->u.lambda.cap_descs) {
                for (int i = 0; i < e->u.lambda.capture_count; i++) {
                    free(e->u.lambda.cap_descs[i]);
                }
                free(e->u.lambda.cap_descs);
            }
            break;
        case EX_INSTANCEOF:
        case EX_CAST:
            free(e->u.typeop.type_name);
            break;
        case EX_NEW_ARRAY:
            free(e->u.new_array.elem_cls);
            break;
        default:
            break;
    }
}

static void free_block(IrBlock *b) {
    if (!b) return;
    for (int i = 0; i < b->count; i++) {
        free(b->items[i].field_name);
        free(b->items[i].field_desc);
        free(b->items[i].field_owner);
        free(b->items[i].ctor_owner);
        free(b->items[i].ctor_desc);
        free(b->items[i].ctor_varargs_elem_cls);
        free(b->items[i].args);
        free(b->items[i].label);
        if (b->items[i].labels) {
            for (int j = 0; j < b->items[i].label_count; j++) {
                free(b->items[i].labels[j]);
            }
            free(b->items[i].labels);
        }
        b->items[i].field_name = NULL;
        b->items[i].field_desc = NULL;
        b->items[i].ctor_owner = NULL;
        b->items[i].ctor_desc = NULL;
        b->items[i].ctor_varargs_elem_cls = NULL;
        b->items[i].args = NULL;
        b->items[i].label = NULL;
        b->items[i].labels = NULL;
        b->items[i].label_count = 0;
        free_block(&b->items[i].then_block);
        free_block(&b->items[i].else_block);
        if (b->items[i].kind == ST_FOR) {
            free_block(&b->items[i].for_init_block);
            free_block(&b->items[i].for_update_block);
        }
        if (b->items[i].kind == ST_SWITCH && b->items[i].cases) {
            for (int j = 0; j < b->items[i].case_count; j++) {
                free_block(&b->items[i].cases[j].body);
            }
            free(b->items[i].cases);
        }
        if (b->items[i].kind == ST_TRY) {
            if (b->items[i].catches) {
                for (int j = 0; j < b->items[i].catch_count; j++) {
                    for (int k = 0; k < b->items[i].catches[j].type_count; k++) {
                        free(b->items[i].catches[j].type_names[k]);
                    }
                    free(b->items[i].catches[j].type_names);
                    free(b->items[i].catches[j].var_name);
                    free_block(&b->items[i].catches[j].body);
                }
                free(b->items[i].catches);
            }
            if (b->items[i].has_finally) free_block(&b->items[i].finally_block);
            if (b->items[i].resources) {
                free(b->items[i].resources);
                b->items[i].resources = NULL;
                b->items[i].resource_count = 0;
            }
        }
    }
    free(b->items);
    b->items = NULL;
    b->count = 0;
}

static void free_method(IrMethod *m) {
    if (!m) return;
    free(m->name);
    free(m->desc);
    for (int i = 0; i < m->param_count; i++) {
        free(m->params[i].name);
        free(m->params[i].type_cls);
    }
    free(m->params);
    for (int i = 0; i < m->locals.max_count && m->locals.names; i++) {
        free(m->locals.names[i]);
        if (m->locals.type_cls) free(m->locals.type_cls[i]);
    }
    free(m->locals.names);
    free(m->locals.types);
    free(m->locals.type_cls);
    for (int i = 0; i < m->throws_count; i++) free(m->throws_names[i]);
    free(m->throws_names);
    m->throws_names = NULL;
    m->throws_count = 0;
    for (int i = 0; i < m->stmt_count; i++) {
        free(m->stmts[i].field_name);
        free(m->stmts[i].field_desc);
        free(m->stmts[i].field_owner);
        free(m->stmts[i].ctor_owner);
        free(m->stmts[i].ctor_desc);
        free(m->stmts[i].ctor_varargs_elem_cls);
        free(m->stmts[i].args);
        free(m->stmts[i].label);
        if (m->stmts[i].labels) {
            for (int j = 0; j < m->stmts[i].label_count; j++) {
                free(m->stmts[i].labels[j]);
            }
            free(m->stmts[i].labels);
        }
        m->stmts[i].field_name = NULL;
        m->stmts[i].field_desc = NULL;
        m->stmts[i].ctor_owner = NULL;
        m->stmts[i].ctor_desc = NULL;
        m->stmts[i].ctor_varargs_elem_cls = NULL;
        m->stmts[i].args = NULL;
        m->stmts[i].label = NULL;
        m->stmts[i].labels = NULL;
        m->stmts[i].label_count = 0;
        free_block(&m->stmts[i].then_block);
        free_block(&m->stmts[i].else_block);
        if (m->stmts[i].kind == ST_FOR) {
            free_block(&m->stmts[i].for_init_block);
            free_block(&m->stmts[i].for_update_block);
        }
        if (m->stmts[i].kind == ST_SWITCH && m->stmts[i].cases) {
            for (int j = 0; j < m->stmts[i].case_count; j++) {
                free_block(&m->stmts[i].cases[j].body);
            }
            free(m->stmts[i].cases);
        }
        if (m->stmts[i].kind == ST_TRY) {
            if (m->stmts[i].catches) {
                for (int j = 0; j < m->stmts[i].catch_count; j++) {
                    for (int k = 0; k < m->stmts[i].catches[j].type_count; k++) {
                        free(m->stmts[i].catches[j].type_names[k]);
                    }
                    free(m->stmts[i].catches[j].type_names);
                    free(m->stmts[i].catches[j].var_name);
                    free_block(&m->stmts[i].catches[j].body);
                }
                free(m->stmts[i].catches);
            }
            if (m->stmts[i].has_finally) free_block(&m->stmts[i].finally_block);
            if (m->stmts[i].resources) {
                free(m->stmts[i].resources);
                m->stmts[i].resources = NULL;
                m->stmts[i].resource_count = 0;
            }
        }
    }
    free(m->stmts);
    free(m->pattern_slots);
    m->pattern_slots = NULL;
}

void ir_free(IrProgram *program) {
    if (!program) return;
    for (int i = 0; i < g_expr_count; i++) free_expr(g_exprs[i]);
    free(g_exprs);
    g_exprs = NULL;
    g_expr_count = 0;
    g_expr_cap = 0;

    if (program->fields) {
        for (int i = 0; i < program->field_count; i++) {
            free(program->fields[i].name);
            free(program->fields[i].desc);
        }
        free(program->fields);
    }
    if (program->methods) {
        for (int i = 0; i < program->method_count; i++) free_method(&program->methods[i]);
        free(program->methods);
    }
    if (program->type_decls && !program->type_decls_borrowed) {
        for (int i = 0; i < program->type_decl_count; i++) {
            free(program->type_decls[i].name);
            free(program->type_decls[i].super_name);
            for (int j = 0; j < program->type_decls[i].iface_count; j++)
                free(program->type_decls[i].ifaces[j]);
            free(program->type_decls[i].ifaces);
        }
        free(program->type_decls);
    }
    program->type_decls = NULL;
    program->type_decl_count = 0;
    program->type_decls_borrowed = 0;
    free(program->class_name);
    free(program->super_name);
    free(program->enclosing_class);
    free(program->enclosing_method);
    free(program->enclosing_desc);
    for (int i = 0; i < program->iface_count; i++) free(program->ifaces[i]);
    free(program->ifaces);
    program->class_name = NULL;
    program->super_name = NULL;
    program->methods = NULL;
    program->method_count = 0;
}
