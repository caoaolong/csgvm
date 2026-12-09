#include "sema.h"
#include "ast.h"
#include "classfile.h"
#include "csg.h"
#include "loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char **names;
    AstType *types;
    int count;
    int cap;
} SemaLocals;

typedef struct {
    const char *src_name;
    const AstProgram *program;
    const AstMethod *method;
    const char *classpath;
    SemaLocals locals;
    int *marks;
    int mark_count;
    int mark_cap;
    int failed;
} Sema;

static void fail_at(Sema *S, int line, int col, const char *msg) {
    if (S->failed) return;
    fprintf(stderr, "%s:%d:%d: error: %s\n", S->src_name, line, col, msg);
    S->failed = 1;
}

static int is_int_type(AstType type) {
    return type == AST_TY_INT || type == AST_TY_BOOL;
}

static int scope_start(const Sema *S) {
    return S->mark_count > 0 ? S->marks[S->mark_count - 1] : 0;
}

static int scope_push(Sema *S, int mark) {
    if (S->mark_count >= S->mark_cap) {
        int cap = S->mark_cap ? S->mark_cap * 2 : 16;
        int *tmp = realloc(S->marks, (size_t)cap * sizeof(*tmp));
        if (!tmp) return -1;
        S->marks = tmp;
        S->mark_cap = cap;
    }
    S->marks[S->mark_count++] = mark;
    return 0;
}

static void scope_pop(Sema *S) {
    if (S->mark_count <= 0) return;
    S->locals.count = S->marks[--S->mark_count];
}

static int locals_find(const SemaLocals *l, const char *name) {
    for (int i = l->count - 1; i >= 0; i--) {
        if (strcmp(l->names[i], name) == 0) return i;
    }
    return -1;
}

static int locals_add(Sema *S, const char *name, AstType type, int line, int col) {
    SemaLocals *l = &S->locals;
    int from = scope_start(S);
    for (int i = from; i < l->count; i++) {
        if (strcmp(l->names[i], name) == 0) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "variable '%s' is already defined in this scope", name);
            fail_at(S, line, col, msg);
            return -1;
        }
    }
    if (l->count >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        char **names = realloc(l->names, (size_t)cap * sizeof(*names));
        if (!names) { fail_at(S, line, col, "out of memory"); return -1; }
        l->names = names;
        AstType *types = realloc(l->types, (size_t)cap * sizeof(*types));
        if (!types) { fail_at(S, line, col, "out of memory"); return -1; }
        l->types = types;
        l->cap = cap;
    }
    l->names[l->count] = (char *)name; /* 借用 AST 中的名字，不负责释放 */
    l->types[l->count] = type;
    l->count++;
    return l->count - 1;
}

static void locals_reset(Sema *S) {
    S->locals.count = 0;
    S->mark_count = 0;
}

static void locals_free(Sema *S) {
    free(S->locals.names);
    free(S->locals.types);
    free(S->marks);
    memset(&S->locals, 0, sizeof(S->locals));
    S->marks = NULL;
    S->mark_count = 0;
    S->mark_cap = 0;
}

static const AstMethod *find_method(const AstProgram *p, const char *name) {
    if (!p || !name) return NULL;
    for (int i = 0; i < p->method_count; i++) {
        if (strcmp(p->methods[i].name, name) == 0) return &p->methods[i];
    }
    return NULL;
}

static const AstField *find_field(const AstProgram *p, const char *name) {
    if (!p || !name) return NULL;
    for (int i = 0; i < p->field_count; i++) {
        if (strcmp(p->fields[i].name, name) == 0) return &p->fields[i];
    }
    return NULL;
}

static int check_field_table(Sema *S, AstProgram *program) {
    for (int i = 0; i < program->field_count; i++) {
        AstField *f = &program->fields[i];
        for (int j = 0; j < i; j++) {
            if (strcmp(program->fields[j].name, f->name) == 0) {
                fail_at(S, f->line, f->col, "duplicate field");
                return -1;
            }
        }
        if (find_method(program, f->name)) {
            fail_at(S, f->line, f->col, "field conflicts with method name");
            return -1;
        }
    }
    for (int i = 0; i < program->method_count; i++) {
        if (find_field(program, program->methods[i].name)) {
            fail_at(S, program->methods[i].line, program->methods[i].col,
                    "method conflicts with field name");
            return -1;
        }
    }
    return 0;
}

static const char *ast_type_desc(AstType type) {
    switch (type) {
        case AST_TY_INT: return "I";
        case AST_TY_BOOL: return "Z";
        case AST_TY_VOID: return "V";
        case AST_TY_STRING: return "Ljava/lang/String;";
        case AST_TY_INT_ARRAY: return "[I";
        case AST_TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case AST_TY_OBJECT: return "Lobject;"; /* 占位，对象方法描述符用 ast_type_desc_obj */
        default: return "I";
    }
}

static const char *ast_type_desc_for(Sema *S, AstType type) {
    if (type == AST_TY_OBJECT) {
        static char obj_buf[128];
        if (!S->program || !S->program->class_name) return "Ljava/lang/Object;";
        snprintf(obj_buf, sizeof(obj_buf), "L%s;", S->program->class_name);
        return obj_buf;
    }
    return ast_type_desc(type);
}

static char *build_ast_descriptor(Sema *S, const AstMethod *m) {
    size_t need = 3;
    for (int i = 0; i < m->param_count; i++) {
        need += strlen(ast_type_desc_for(S, m->params[i].type));
    }
    need += strlen(ast_type_desc_for(S, m->return_type));
    char *buf = malloc(need);
    if (!buf) return NULL;
    char *p = buf;
    *p++ = '(';
    for (int i = 0; i < m->param_count; i++) {
        const char *d = ast_type_desc_for(S, m->params[i].type);
        size_t n = strlen(d);
        memcpy(p, d, n);
        p += n;
    }
    *p++ = ')';
    {
        const char *d = ast_type_desc_for(S, m->return_type);
        size_t n = strlen(d);
        memcpy(p, d, n);
        p += n;
    }
    *p = '\0';
    return buf;
}

static int desc_arg_count(const char *d) {
    if (!d || *d != '(') return -1;
    int n = 0;
    const char *p = d + 1;
    while (*p && *p != ')') {
        if (*p == 'L') {
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
            n++;
        } else if (*p == '[') {
            while (*p == '[') p++;
            if (*p == 'L') {
                while (*p && *p != ';') p++;
                if (*p == ';') p++;
            } else if (*p) {
                p++;
            }
            n++;
        } else {
            p++;
            n++;
        }
    }
    return n;
}

static AstType desc_return_type(const char *desc) {
    const char *p = desc ? strchr(desc, ')') : NULL;
    if (!p) return AST_TY_VOID;
    p++;
    if (*p == 'V') return AST_TY_VOID;
    if (*p == 'I') return AST_TY_INT;
    if (*p == 'Z') return AST_TY_BOOL;
    if (*p == '[' && p[1] == 'I') return AST_TY_INT_ARRAY;
    if (*p == '[' && p[1] == 'L') return AST_TY_STRING_ARRAY;
    if (*p == 'L' && strncmp(p, "Ljava/lang/String;", 18) == 0) return AST_TY_STRING;
    return AST_TY_INT;
}

/* 从 classpath 加载类文件并按名查找方法；成功时 *out_desc 为 strdup 的描述符。 */
static int resolve_external_method(Sema *S, const char *owner, const char *name,
                                   char **out_desc, AstType *out_ret, int *out_arity) {
    char path[512];
    if (cl_find_class_file(S->classpath, owner, path, sizeof(path)) != 0) {
        return -1;
    }
    size_t len = 0;
    uint8_t *bytes = read_file(path, &len);
    if (!bytes) return -1;
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    if (cf_read(bytes, len, &cf) != 0) {
        free(bytes);
        return -1;
    }
    const MethodInfo *m = cf_find_method_named(&cf, name);
    if (!m) {
        cf_free(&cf);
        free(bytes);
        return -1;
    }
    const char *desc = cf_utf8(&cf, m->desc_index);
    if (!desc) {
        cf_free(&cf);
        free(bytes);
        return -1;
    }
    {
        size_t n = strlen(desc);
        char *copy = malloc(n + 1);
        if (!copy) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        memcpy(copy, desc, n + 1);
        *out_desc = copy;
    }
    *out_ret = desc_return_type(desc);
    *out_arity = desc_arg_count(desc);
    cf_free(&cf);
    free(bytes);
    return 0;
}

static int init_method_params(Sema *S, const AstMethod *m) {
    locals_reset(S);
    if (!m->is_static) {
        if (locals_add(S, "this", AST_TY_OBJECT, m->line, m->col) < 0) {
            return -1;
        }
    }
    for (int i = 0; i < m->param_count; i++) {
        if (locals_add(S, m->params[i].name, m->params[i].type,
                       m->line, m->col) < 0) {
            return -1;
        }
    }
    return 0;
}

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* 简单名是否可当作他类静态调用的限定名（Util.foo） */
static int try_external_static_call(Sema *S, AstExpr *e) {
    if (!e || e->kind != AST_EX_CALL || !e->u.call.receiver ||
        e->u.call.owner) {
        return 0;
    }
    AstExpr *recv = e->u.call.receiver;
    if (recv->kind != AST_EX_NAME || !recv->u.name.name) return 0;
    const char *owner = recv->u.name.name;
    if (locals_find(&S->locals, owner) >= 0) return 0;
    if (find_field(S->program, owner)) return 0;
    char *desc = NULL;
    AstType ret = AST_TY_VOID;
    int arity = -1;
    if (resolve_external_method(S, owner, e->u.call.name, &desc, &ret, &arity) != 0) {
        return 0;
    }
    free(desc);
    e->u.call.owner = dup_text(owner);
    if (!e->u.call.owner) {
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    e->u.call.receiver = NULL;
    return 1;
}

static AstExpr *synthetic_this_expr(int line, int col) {
    AstExpr *e = ast_alloc_expr();
    if (!e) return NULL;
    e->kind = AST_EX_NAME;
    e->line = line;
    e->col = col;
    e->ty = AST_TY_OBJECT;
    e->u.name.name = dup_text("this");
    e->u.name.is_field = 0;
    if (!e->u.name.name) return NULL;
    return e;
}

/* ---------- Resolve ---------- */

static int resolve_expr(Sema *S, AstExpr *e);
static int resolve_stmt(Sema *S, AstStmt *s);
static int resolve_block(Sema *S, AstBlock *b, int push_scope);

static int resolve_expr(Sema *S, AstExpr *e) {
    if (!e || S->failed) return S->failed ? -1 : 0;
    switch (e->kind) {
        case AST_EX_INT:
            e->ty = AST_TY_INT;
            return 0;
        case AST_EX_BOOL:
            e->ty = AST_TY_BOOL;
            return 0;
        case AST_EX_STRING:
            e->ty = AST_TY_STRING;
            return 0;
        case AST_EX_NAME: {
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx >= 0) {
                e->u.name.is_field = 0;
                e->ty = S->locals.types[idx];
                return 0;
            }
            const AstField *f = find_field(S->program, e->u.name.name);
            if (f && !f->is_static) {
                if (!S->method || S->method->is_static) {
                    fail_at(S, e->line, e->col, "instance field in static context");
                    return -1;
                }
                e->u.name.is_field = 2;
                e->ty = f->type;
                return 0;
            }
            if (!f || !f->is_static) {
                fail_at(S, e->line, e->col, "undeclared variable");
                return -1;
            }
            e->u.name.is_field = 1;
            e->ty = f->type;
            return 0;
        }
        case AST_EX_NEW_OBJECT:
            e->ty = AST_TY_OBJECT;
            return 0;
        case AST_EX_FIELD:
            if (resolve_expr(S, e->u.field.object) != 0) return -1;
            return 0;
        case AST_EX_NEG:
        case AST_EX_NOT:
        case AST_EX_ARRAY_LENGTH:
            return resolve_expr(S, e->u.operand);
        case AST_EX_BIN:
            if (resolve_expr(S, e->u.bin.lhs) != 0) return -1;
            return resolve_expr(S, e->u.bin.rhs);
        case AST_EX_CMP:
            if (resolve_expr(S, e->u.cmp.lhs) != 0) return -1;
            return resolve_expr(S, e->u.cmp.rhs);
        case AST_EX_LOGIC:
            if (resolve_expr(S, e->u.logic.lhs) != 0) return -1;
            return resolve_expr(S, e->u.logic.rhs);
        case AST_EX_CALL:
            if (e->u.call.receiver) {
                int ext = try_external_static_call(S, e);
                if (ext < 0) return -1;
            }
            if (e->u.call.receiver && resolve_expr(S, e->u.call.receiver) != 0) {
                return -1;
            }
            for (int i = 0; i < e->u.call.arg_count; i++) {
                if (resolve_expr(S, e->u.call.args[i]) != 0) return -1;
            }
            return 0;
        case AST_EX_NEW_ARRAY:
            return resolve_expr(S, e->u.new_array.size);
        case AST_EX_ARRAY_LOAD:
            if (resolve_expr(S, e->u.at.array) != 0) return -1;
            return resolve_expr(S, e->u.at.index);
        default:
            fail_at(S, e->line, e->col, "unsupported expression");
            return -1;
    }
}

static int resolve_stmt(Sema *S, AstStmt *s) {
    if (!s || S->failed) return S->failed ? -1 : 0;
    switch (s->kind) {
        case AST_ST_PRINT:
        case AST_ST_RETURN:
        case AST_ST_EXPR:
            return resolve_expr(S, s->expr);
        case AST_ST_DECL:
            if (resolve_expr(S, s->expr) != 0) return -1;
            if (locals_add(S, s->name, s->type, s->line, s->col) < 0) return -1;
            return 0;
        case AST_ST_ASSIGN: {
            int idx = locals_find(&S->locals, s->name);
            if (idx >= 0) {
                s->name_is_field = 0;
                s->type = S->locals.types[idx];
                return resolve_expr(S, s->expr);
            }
            const AstField *f = find_field(S->program, s->name);
            if (f && !f->is_static) {
                if (!S->method || S->method->is_static) {
                    fail_at(S, s->line, s->col, "instance field in static context");
                    return -1;
                }
                s->name_is_field = 2;
                s->type = f->type;
                return resolve_expr(S, s->expr);
            }
            if (!f || !f->is_static) {
                fail_at(S, s->line, s->col, "assignment to undeclared variable");
                return -1;
            }
            s->name_is_field = 1;
            s->type = f->type;
            return resolve_expr(S, s->expr);
        }
        case AST_ST_FIELD_STORE:
            if (resolve_expr(S, s->object) != 0) return -1;
            return resolve_expr(S, s->expr);
        case AST_ST_ARRAY_STORE: {
            int idx = locals_find(&S->locals, s->name);
            if (idx < 0) {
                fail_at(S, s->line, s->col, "assignment to undeclared variable");
                return -1;
            }
            AstType arr = S->locals.types[idx];
            if (!ast_is_array(arr)) {
                fail_at(S, s->line, s->col, "subscripted value is not an array");
                return -1;
            }
            s->type = ast_element_type(arr);
            if (resolve_expr(S, s->index) != 0) return -1;
            return resolve_expr(S, s->expr);
        }
        case AST_ST_IF:
            if (resolve_expr(S, s->expr) != 0) return -1;
            if (resolve_block(S, &s->then_block, 1) != 0) return -1;
            if (s->else_block.count > 0 &&
                resolve_block(S, &s->else_block, 1) != 0) {
                return -1;
            }
            return 0;
        case AST_ST_WHILE:
            if (resolve_expr(S, s->expr) != 0) return -1;
            return resolve_block(S, &s->then_block, 1);
        case AST_ST_BLOCK:
            return resolve_block(S, &s->then_block, 1);
        case AST_ST_FOR: {
            if (scope_push(S, S->locals.count) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (s->for_init && resolve_stmt(S, s->for_init) != 0) {
                scope_pop(S);
                return -1;
            }
            if (s->for_cond && resolve_expr(S, s->for_cond) != 0) {
                scope_pop(S);
                return -1;
            }
            if (resolve_block(S, &s->for_body, 1) != 0) {
                scope_pop(S);
                return -1;
            }
            if (s->for_update && resolve_stmt(S, s->for_update) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            return 0;
        }
        default:
            fail_at(S, s->line, s->col, "unsupported statement");
            return -1;
    }
}

static int resolve_block(Sema *S, AstBlock *b, int push_scope) {
    if (push_scope) {
        if (scope_push(S, S->locals.count) != 0) {
            fail_at(S, 1, 1, "out of memory");
            return -1;
        }
    }
    for (int i = 0; i < b->count && !S->failed; i++) {
        if (resolve_stmt(S, &b->items[i]) != 0) {
            if (push_scope) scope_pop(S);
            return -1;
        }
    }
    if (push_scope) scope_pop(S);
    return S->failed ? -1 : 0;
}

static int resolve_method(Sema *S, AstMethod *m) {
    S->method = m;
    if (init_method_params(S, m) != 0) return -1;
    return resolve_block(S, &m->body, 1);
}

static int pass_resolve(Sema *S, AstProgram *program) {
    if (check_field_table(S, program) != 0) return -1;
    /* 字段初值在无 locals 环境下解析 */
    locals_reset(S);
    for (int i = 0; i < program->field_count; i++) {
        AstField *f = &program->fields[i];
        if (f->init && resolve_expr(S, f->init) != 0) return -1;
    }
    for (int i = 0; i < program->method_count; i++) {
        if (resolve_method(S, &program->methods[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- Typecheck ---------- */

static AstType type_of(Sema *S, AstExpr *e);
static int typecheck_stmt(Sema *S, AstStmt *s);
static int typecheck_block(Sema *S, AstBlock *b, int push_scope);

static AstType type_of(Sema *S, AstExpr *e) {
    if (!e || S->failed) return AST_TY_VOID;
    switch (e->kind) {
        case AST_EX_INT:
            e->ty = AST_TY_INT;
            return e->ty;
        case AST_EX_BOOL:
            e->ty = AST_TY_BOOL;
            return e->ty;
        case AST_EX_STRING:
            e->ty = AST_TY_STRING;
            return e->ty;
        case AST_EX_NEW_OBJECT:
            e->ty = AST_TY_OBJECT;
            return e->ty;
        case AST_EX_FIELD: {
            AstType ot = type_of(S, e->u.field.object);
            if (S->failed) return AST_TY_VOID;
            if (ot != AST_TY_OBJECT) {
                fail_at(S, e->line, e->col, "instance field access requires object");
                return AST_TY_VOID;
            }
            const AstField *f = find_field(S->program, e->u.field.name);
            if (!f || f->is_static) {
                char msg[160];
                snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                         e->u.field.name ? e->u.field.name : "?");
                fail_at(S, e->line, e->col, msg);
                return AST_TY_VOID;
            }
            e->ty = f->type;
            return e->ty;
        }
        case AST_EX_NAME: {
            if (e->u.name.is_field == 1 || e->u.name.is_field == 2) {
                const AstField *f = find_field(S->program, e->u.name.name);
                if (!f) {
                    fail_at(S, e->line, e->col, "undeclared variable");
                    return AST_TY_VOID;
                }
                if (e->u.name.is_field == 1 && !f->is_static) {
                    fail_at(S, e->line, e->col, "undeclared variable");
                    return AST_TY_VOID;
                }
                if (e->u.name.is_field == 2 && f->is_static) {
                    fail_at(S, e->line, e->col, "undeclared variable");
                    return AST_TY_VOID;
                }
                e->ty = f->type;
                return e->ty;
            }
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx < 0) {
                fail_at(S, e->line, e->col, "undeclared variable");
                return AST_TY_VOID;
            }
            e->ty = S->locals.types[idx];
            return e->ty;
        }
        case AST_EX_NEG: {
            AstType t = type_of(S, e->u.operand);
            if (S->failed) return AST_TY_VOID;
            if (t != AST_TY_INT) {
                fail_at(S, e->line, e->col, "unary minus requires int");
                return AST_TY_VOID;
            }
            e->ty = AST_TY_INT;
            return e->ty;
        }
        case AST_EX_NOT: {
            type_of(S, e->u.operand);
            if (S->failed) return AST_TY_VOID;
            e->ty = AST_TY_BOOL;
            return e->ty;
        }
        case AST_EX_BIN: {
            AstType l = type_of(S, e->u.bin.lhs);
            AstType r = type_of(S, e->u.bin.rhs);
            if (S->failed) return AST_TY_VOID;
            /* 任一侧是 String 时，+ 是拼接（JLS 15.18.1），结果仍是 String */
            if (l == AST_TY_STRING || r == AST_TY_STRING) {
                if (e->u.bin.op != AST_OP_ADD) {
                    fail_at(S, e->line, e->col,
                            "only + can concatenate strings");
                    return AST_TY_VOID;
                }
                AstType other = (l == AST_TY_STRING) ? r : l;
                if (other != AST_TY_STRING && other != AST_TY_INT &&
                    other != AST_TY_BOOL) {
                    fail_at(S, e->line, e->col,
                            "string concatenation requires int, boolean, or String operand");
                    return AST_TY_VOID;
                }
                e->ty = AST_TY_STRING;
                return e->ty;
            }
            if (l != AST_TY_INT || r != AST_TY_INT) {
                fail_at(S, e->line, e->col, "arithmetic requires int operands");
                return AST_TY_VOID;
            }
            e->ty = AST_TY_INT;
            return e->ty;
        }
        case AST_EX_CMP: {
            AstType l = type_of(S, e->u.cmp.lhs);
            AstType r = type_of(S, e->u.cmp.rhs);
            if (S->failed) return AST_TY_VOID;
            if (!is_int_type(l) || !is_int_type(r)) {
                fail_at(S, e->line, e->col, "comparison requires numeric operands");
                return AST_TY_VOID;
            }
            e->ty = AST_TY_BOOL;
            return e->ty;
        }
        case AST_EX_LOGIC: {
            type_of(S, e->u.logic.lhs);
            if (S->failed) return AST_TY_VOID;
            type_of(S, e->u.logic.rhs);
            if (S->failed) return AST_TY_VOID;
            e->ty = AST_TY_BOOL;
            return e->ty;
        }
        case AST_EX_CALL: {
            for (int i = 0; i < e->u.call.arg_count; i++) {
                type_of(S, e->u.call.args[i]);
                if (S->failed) return AST_TY_VOID;
            }
            free(e->u.call.desc);
            e->u.call.desc = NULL;

            if (e->u.call.owner) {
                char *desc = NULL;
                AstType ret = AST_TY_VOID;
                int arity = -1;
                if (resolve_external_method(S, e->u.call.owner, e->u.call.name,
                                            &desc, &ret, &arity) != 0) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "unknown method '%s.%s'",
                             e->u.call.owner, e->u.call.name);
                    fail_at(S, e->line, e->col, msg);
                    return AST_TY_VOID;
                }
                if (arity != e->u.call.arg_count) {
                    free(desc);
                    fail_at(S, e->line, e->col, "wrong number of arguments");
                    return AST_TY_VOID;
                }
                e->u.call.desc = desc;
                e->ty = ret;
                return e->ty;
            }

            if (e->u.call.receiver) {
                AstType rt = type_of(S, e->u.call.receiver);
                if (S->failed) return AST_TY_VOID;
                if (rt != AST_TY_OBJECT) {
                    fail_at(S, e->line, e->col, "instance method call requires object");
                    return AST_TY_VOID;
                }
                const AstMethod *callee = find_method(S->program, e->u.call.name);
                if (!callee) {
                    fail_at(S, e->line, e->col, "unknown method call");
                    return AST_TY_VOID;
                }
                if (callee->is_static) {
                    fail_at(S, e->line, e->col, "static method called on instance");
                    return AST_TY_VOID;
                }
                if (callee->param_count != e->u.call.arg_count) {
                    fail_at(S, e->line, e->col, "wrong number of arguments");
                    return AST_TY_VOID;
                }
                for (int i = 0; i < callee->param_count; i++) {
                    AstType at = e->u.call.args[i]->ty;
                    AstType pt = callee->params[i].type;
                    if (at != pt && !(is_int_type(at) && is_int_type(pt))) {
                        fail_at(S, e->line, e->col, "argument type mismatch");
                        return AST_TY_VOID;
                    }
                }
                e->u.call.desc = build_ast_descriptor(S, callee);
                if (!e->u.call.desc) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return AST_TY_VOID;
                }
                e->ty = callee->return_type;
                return e->ty;
            }

            const AstMethod *callee = find_method(S->program, e->u.call.name);
            if (!callee) {
                fail_at(S, e->line, e->col, "unknown method call");
                return AST_TY_VOID;
            }
            if (!callee->is_static) {
                if (!S->method || S->method->is_static) {
                    fail_at(S, e->line, e->col, "instance method call from static context");
                    return AST_TY_VOID;
                }
                if (!e->u.call.receiver) {
                    e->u.call.receiver = synthetic_this_expr(e->line, e->col);
                    if (!e->u.call.receiver) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return AST_TY_VOID;
                    }
                }
            }
            if (callee->param_count != e->u.call.arg_count) {
                fail_at(S, e->line, e->col, "wrong number of arguments");
                return AST_TY_VOID;
            }
            for (int i = 0; i < callee->param_count; i++) {
                AstType at = e->u.call.args[i]->ty;
                AstType pt = callee->params[i].type;
                if (at != pt && !(is_int_type(at) && is_int_type(pt))) {
                    fail_at(S, e->line, e->col, "argument type mismatch");
                    return AST_TY_VOID;
                }
            }
            e->u.call.desc = build_ast_descriptor(S, callee);
            if (!e->u.call.desc) {
                fail_at(S, e->line, e->col, "out of memory");
                return AST_TY_VOID;
            }
            e->ty = callee->return_type;
            return e->ty;
        }
        case AST_EX_NEW_ARRAY: {
            AstType size_ty = type_of(S, e->u.new_array.size);
            if (S->failed) return AST_TY_VOID;
            if (size_ty != AST_TY_INT) {
                fail_at(S, e->line, e->col, "array size must be int");
                return AST_TY_VOID;
            }
            e->ty = e->u.new_array.elem_type == AST_TY_INT
                        ? AST_TY_INT_ARRAY
                        : AST_TY_STRING_ARRAY;
            return e->ty;
        }
        case AST_EX_ARRAY_LOAD: {
            AstType arr = type_of(S, e->u.at.array);
            if (S->failed) return AST_TY_VOID;
            if (!ast_is_array(arr)) {
                fail_at(S, e->line, e->col, "subscripted value is not an array");
                return AST_TY_VOID;
            }
            AstType idx = type_of(S, e->u.at.index);
            if (S->failed) return AST_TY_VOID;
            if (idx != AST_TY_INT) {
                fail_at(S, e->line, e->col, "array index must be int");
                return AST_TY_VOID;
            }
            e->ty = ast_element_type(arr);
            return e->ty;
        }
        case AST_EX_ARRAY_LENGTH: {
            AstType arr = type_of(S, e->u.operand);
            if (S->failed) return AST_TY_VOID;
            if (!ast_is_array(arr)) {
                fail_at(S, e->line, e->col, ".length requires an array");
                return AST_TY_VOID;
            }
            e->ty = AST_TY_INT;
            return e->ty;
        }
        default:
            fail_at(S, e->line, e->col, "unsupported expression");
            return AST_TY_VOID;
    }
}

static int typecheck_stmt(Sema *S, AstStmt *s) {
    if (!s || S->failed) return S->failed ? -1 : 0;
    switch (s->kind) {
        case AST_ST_PRINT: {
            AstType t = type_of(S, s->expr);
            if (S->failed) return -1;
            if (t != AST_TY_INT && t != AST_TY_BOOL && t != AST_TY_STRING &&
                t != AST_TY_OBJECT) {
                fail_at(S, s->line, s->col, "println requires int, boolean or String");
                return -1;
            }
            return 0;
        }
        case AST_ST_RETURN:
            type_of(S, s->expr);
            return S->failed ? -1 : 0;
        case AST_ST_EXPR:
            type_of(S, s->expr);
            return S->failed ? -1 : 0;
        case AST_ST_DECL: {
            AstType got = type_of(S, s->expr);
            if (S->failed) return -1;
            AstType want = s->type;
            if (!(want == got || (is_int_type(want) && is_int_type(got)) ||
                  (want == AST_TY_OBJECT && got == AST_TY_OBJECT))) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            if (locals_add(S, s->name, s->type, s->line, s->col) < 0) return -1;
            return 0;
        }
        case AST_ST_ASSIGN: {
            if (s->name_is_field == 0) {
                int idx = locals_find(&S->locals, s->name);
                if (idx < 0) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                s->type = S->locals.types[idx];
            } else if (s->name_is_field == 2) {
                const AstField *f = find_field(S->program, s->name);
                if (!f || f->is_static) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                s->type = f->type;
            } else {
                const AstField *f = find_field(S->program, s->name);
                if (!f || !f->is_static) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                s->type = f->type;
            }
            AstType got = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!(s->type == got || (is_int_type(s->type) && is_int_type(got)))) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            return 0;
        }
        case AST_ST_FIELD_STORE: {
            AstType ot = type_of(S, s->object);
            if (S->failed) return -1;
            if (ot != AST_TY_OBJECT) {
                fail_at(S, s->line, s->col, "instance field store requires object");
                return -1;
            }
            const AstField *f = find_field(S->program, s->name);
            if (!f || f->is_static) {
                fail_at(S, s->line, s->col, "unknown instance field");
                return -1;
            }
            s->type = f->type;
            AstType got = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!(s->type == got || (is_int_type(s->type) && is_int_type(got)))) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            return 0;
        }
        case AST_ST_ARRAY_STORE: {
            int idx = locals_find(&S->locals, s->name);
            if (idx < 0) {
                fail_at(S, s->line, s->col, "assignment to undeclared variable");
                return -1;
            }
            AstType arr = S->locals.types[idx];
            if (!ast_is_array(arr)) {
                fail_at(S, s->line, s->col, "subscripted value is not an array");
                return -1;
            }
            s->type = ast_element_type(arr);
            AstType index_t = type_of(S, s->index);
            if (S->failed) return -1;
            if (index_t != AST_TY_INT) {
                fail_at(S, s->line, s->col, "array index must be int");
                return -1;
            }
            AstType val = type_of(S, s->expr);
            if (S->failed) return -1;
            if (val != s->type) {
                fail_at(S, s->line, s->col, "array element type mismatch");
                return -1;
            }
            return 0;
        }
        case AST_ST_IF:
            type_of(S, s->expr);
            if (S->failed) return -1;
            if (typecheck_block(S, &s->then_block, 1) != 0) return -1;
            if (s->else_block.count > 0 &&
                typecheck_block(S, &s->else_block, 1) != 0) {
                return -1;
            }
            return 0;
        case AST_ST_WHILE:
            type_of(S, s->expr);
            if (S->failed) return -1;
            return typecheck_block(S, &s->then_block, 1);
        case AST_ST_BLOCK:
            return typecheck_block(S, &s->then_block, 1);
        case AST_ST_FOR: {
            if (scope_push(S, S->locals.count) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (s->for_init && typecheck_stmt(S, s->for_init) != 0) {
                scope_pop(S);
                return -1;
            }
            if (s->for_cond) {
                type_of(S, s->for_cond);
                if (S->failed) {
                    scope_pop(S);
                    return -1;
                }
            }
            if (typecheck_block(S, &s->for_body, 1) != 0) {
                scope_pop(S);
                return -1;
            }
            if (s->for_update && typecheck_stmt(S, s->for_update) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            return 0;
        }
        default:
            fail_at(S, s->line, s->col, "unsupported statement");
            return -1;
    }
}

static int typecheck_block(Sema *S, AstBlock *b, int push_scope) {
    if (push_scope) {
        if (scope_push(S, S->locals.count) != 0) {
            fail_at(S, 1, 1, "out of memory");
            return -1;
        }
    }
    for (int i = 0; i < b->count && !S->failed; i++) {
        if (typecheck_stmt(S, &b->items[i]) != 0) {
            if (push_scope) scope_pop(S);
            return -1;
        }
    }
    if (push_scope) scope_pop(S);
    return S->failed ? -1 : 0;
}

static int typecheck_method(Sema *S, AstMethod *m) {
    S->method = m;
    if (init_method_params(S, m) != 0) return -1;
    return typecheck_block(S, &m->body, 1);
}

static int pass_typecheck(Sema *S, AstProgram *program) {
    for (int i = 0; i < program->method_count; i++) {
        AstMethod *m = &program->methods[i];
        if (strcmp(m->name, "main") == 0 && !m->is_static) {
            fail_at(S, m->line, m->col, "main must be static");
            return -1;
        }
    }
    locals_reset(S);
    for (int i = 0; i < program->field_count; i++) {
        AstField *f = &program->fields[i];
        if (!f->init) continue;
        AstType got = type_of(S, f->init);
        if (S->failed) return -1;
        if (!(f->type == got || (is_int_type(f->type) && is_int_type(got)))) {
            fail_at(S, f->line, f->col, "field initializer type mismatch");
            return -1;
        }
    }
    for (int i = 0; i < program->method_count; i++) {
        if (typecheck_method(S, &program->methods[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- Returns ---------- */

static int stmt_always_returns(const AstStmt *s);
static int block_always_returns(const AstBlock *b);

static int block_always_returns(const AstBlock *b) {
    for (int i = 0; i < b->count; i++) {
        if (stmt_always_returns(&b->items[i])) return 1;
    }
    return 0;
}

static int stmt_always_returns(const AstStmt *s) {
    switch (s->kind) {
        case AST_ST_RETURN:
            return 1;
        case AST_ST_IF:
            if (s->then_block.count == 0 || s->else_block.count == 0) return 0;
            return block_always_returns(&s->then_block) &&
                   block_always_returns(&s->else_block);
        case AST_ST_BLOCK:
            return block_always_returns(&s->then_block);
        case AST_ST_WHILE:
            /* 语言目前没有 break/continue，字面 true 的循环不会走到块末尾。 */
            if (s->expr && s->expr->kind == AST_EX_BOOL && s->expr->u.int_value == 1)
                return 1;
            return 0;
        case AST_ST_FOR:
            /* for 降糖后若 cond 恒真则等同 while(true)；缺省 cond 视为恒真 */
            if (!s->for_cond) return 1;
            if (s->for_cond->kind == AST_EX_BOOL && s->for_cond->u.int_value == 1)
                return 1;
            return 0;
        default:
            return 0;
    }
}

static int pass_returns(Sema *S, AstProgram *program) {
    for (int i = 0; i < program->method_count; i++) {
        AstMethod *m = &program->methods[i];
        if (m->return_type == AST_TY_VOID) continue;
        if (!block_always_returns(&m->body)) {
            fail_at(S, m->line, m->col, "missing return statement");
            return -1;
        }
    }
    return 0;
}

int sema_analyze(AstProgram *program, const char *classpath) {
    if (!program) return -1;
    Sema S;
    memset(&S, 0, sizeof(S));
    S.src_name = program->src_name ? program->src_name : "<input>";
    S.program = program;
    S.classpath = (classpath && classpath[0]) ? classpath : ".";

    if (pass_resolve(&S, program) != 0) {
        locals_free(&S);
        return -1;
    }
    if (pass_typecheck(&S, program) != 0) {
        locals_free(&S);
        return -1;
    }
    if (pass_returns(&S, program) != 0) {
        locals_free(&S);
        return -1;
    }
    locals_free(&S);
    return S.failed ? -1 : 0;
}
