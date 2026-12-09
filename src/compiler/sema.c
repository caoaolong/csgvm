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
    AstTypeRef *types;
    int count;
    int cap;
} SemaLocals;

/* 类型表的一项：一个已声明的类 */
typedef struct {
    const AstClass *decl;
    int super;          /* 父类在表里的下标；-1 表示 java/lang/Object */
} ClassInfo;

typedef struct {
    const AstField *field;
    const AstClass *owner;
} FieldRef;

typedef struct {
    const AstMethod *method;
    const AstClass *owner;
} MethodRef;

typedef struct {
    const char *src_name;
    const AstProgram *program;
    const AstClass *cls;        /* 当前正在分析的类 */
    const AstMethod *method;
    const char *classpath;
    ClassInfo *classes;
    int class_count;
    SemaLocals locals;
    int *marks;
    int mark_count;
    int mark_cap;
    char **scratch;             /* 外部描述符解析出的类名，分析结束时统一释放 */
    int scratch_count;
    int scratch_cap;
    int failed;
} Sema;

static void fail_at(Sema *S, int line, int col, const char *msg) {
    if (S->failed) return;
    fprintf(stderr, "%s:%d:%d: error: %s\n", S->src_name, line, col, msg);
    S->failed = 1;
}

static int is_int_type(AstTypeRef t) {
    return t.kind == AST_TY_INT || t.kind == AST_TY_BOOL;
}

/* ---------- 字符串与类型表 ---------- */

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static const char *sema_intern(Sema *S, const char *s) {
    if (!s) return NULL;
    if (S->scratch_count >= S->scratch_cap) {
        int cap = S->scratch_cap ? S->scratch_cap * 2 : 8;
        char **tmp = realloc(S->scratch, (size_t)cap * sizeof(*tmp));
        if (!tmp) return NULL;
        S->scratch = tmp;
        S->scratch_cap = cap;
    }
    char *copy = dup_text(s);
    if (!copy) return NULL;
    S->scratch[S->scratch_count++] = copy;
    return copy;
}

static int class_index(const Sema *S, const char *name) {
    if (!S || !name) return -1;
    for (int i = 0; i < S->class_count; i++) {
        if (S->classes[i].decl->name && strcmp(S->classes[i].decl->name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* src 是否是 dst 的同类或子类（沿 super 链） */
static int class_is_sub(const Sema *S, int src, int dst) {
    int guard = 0;
    while (src >= 0 && guard <= S->class_count) {
        if (src == dst) return 1;
        src = S->classes[src].super;
        guard++;
    }
    return 0;
}

static int ty_same(AstTypeRef a, AstTypeRef b) {
    if (a.kind != b.kind) return 0;
    if (a.kind != AST_TY_OBJECT) return 1;
    if (!a.cls || !b.cls) return 0;
    return strcmp(a.cls, b.cls) == 0;
}

/* 赋值兼容性（JLS 5.2 的简化版）：int/boolean 互通，引用类型按子类关系 */
static int ty_assignable(const Sema *S, AstTypeRef dst, AstTypeRef src) {
    if (is_int_type(dst) && is_int_type(src)) return 1;
    if (ty_same(dst, src)) return 1;
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT) {
        int d = class_index(S, dst.cls);
        int s = class_index(S, src.cls);
        if (d >= 0 && s >= 0) return class_is_sub(S, s, d);
    }
    return 0;
}

static const char *ty_desc(AstTypeRef t, char *buf, size_t cap) {
    switch (t.kind) {
        case AST_TY_INT: return "I";
        case AST_TY_BOOL: return "Z";
        case AST_TY_VOID: return "V";
        case AST_TY_STRING: return "Ljava/lang/String;";
        case AST_TY_INT_ARRAY: return "[I";
        case AST_TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case AST_TY_OBJECT:
            if (!t.cls) return "Ljava/lang/Object;";
            snprintf(buf, cap, "L%s;", t.cls);
            return buf;
        default: return "I";
    }
}

/* ---------- 作用域 ---------- */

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

static int locals_add(Sema *S, const char *name, AstTypeRef type, int line, int col) {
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
        AstTypeRef *types = realloc(l->types, (size_t)cap * sizeof(*types));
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
    for (int i = 0; i < S->scratch_count; i++) free(S->scratch[i]);
    free(S->scratch);
    S->scratch = NULL;
    S->scratch_count = 0;
    S->scratch_cap = 0;
}

/* ---------- 成员查找（沿父类链上溯） ---------- */

static int field_lookup(const Sema *S, const char *cls_name, const char *name,
                        FieldRef *out) {
    int ci = class_index(S, cls_name);
    int guard = 0;
    while (ci >= 0 && guard++ <= S->class_count) {
        const AstClass *cl = S->classes[ci].decl;
        for (int i = 0; i < cl->field_count; i++) {
            if (cl->fields[i].name && strcmp(cl->fields[i].name, name) == 0) {
                if (out) {
                    out->field = &cl->fields[i];
                    out->owner = cl;
                }
                return 1;
            }
        }
        ci = S->classes[ci].super;
    }
    return 0;
}

static int method_lookup(const Sema *S, const char *cls_name, const char *name,
                         MethodRef *out) {
    int ci = class_index(S, cls_name);
    int guard = 0;
    while (ci >= 0 && guard++ <= S->class_count) {
        const AstClass *cl = S->classes[ci].decl;
        for (int i = 0; i < cl->method_count; i++) {
            if (cl->methods[i].name && strcmp(cl->methods[i].name, name) == 0) {
                if (out) {
                    out->method = &cl->methods[i];
                    out->owner = cl;
                }
                return 1;
            }
        }
        ci = S->classes[ci].super;
    }
    return 0;
}

static int check_class_table(Sema *S, AstProgram *program) {
    for (int i = 0; i < program->class_count; i++) {
        AstClass *cl = &program->classes[i];
        if (cl->super_name) {
            int si = class_index(S, cl->super_name);
            if (si < 0) {
                /* 允许继承 classpath 上的类（例如后续的 java/lang/Exception） */
                char path[512];
                if (cl_find_class_file(S->classpath, cl->super_name, path, sizeof(path)) != 0) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "unknown superclass '%s'", cl->super_name);
                    fail_at(S, cl->line, cl->col, msg);
                    return -1;
                }
                S->classes[i].super = -1;
            } else if (si == i) {
                fail_at(S, cl->line, cl->col, "class cannot extend itself");
                return -1;
            } else {
                S->classes[i].super = si;
            }
        } else {
            S->classes[i].super = -1;
        }
    }
    /* 继承环检测 */
    for (int i = 0; i < program->class_count; i++) {
        int cur = S->classes[i].super;
        int steps = 0;
        while (cur >= 0 && steps <= program->class_count) {
            if (cur == i) {
                fail_at(S, program->classes[i].line, program->classes[i].col,
                        "cyclic inheritance");
                return -1;
            }
            cur = S->classes[cur].super;
            steps++;
        }
    }
    return 0;
}

static int check_field_table(Sema *S, AstClass *cl) {
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        for (int j = 0; j < i; j++) {
            if (strcmp(cl->fields[j].name, f->name) == 0) {
                fail_at(S, f->line, f->col, "duplicate field");
                return -1;
            }
        }
        for (int j = 0; j < cl->method_count; j++) {
            if (strcmp(cl->methods[j].name, f->name) == 0) {
                fail_at(S, f->line, f->col, "field conflicts with method name");
                return -1;
            }
        }
    }
    for (int i = 0; i < cl->method_count; i++) {
        for (int j = 0; j < cl->field_count; j++) {
            if (strcmp(cl->fields[j].name, cl->methods[i].name) == 0) {
                fail_at(S, cl->methods[i].line, cl->methods[i].col,
                        "method conflicts with field name");
                return -1;
            }
        }
    }
    return 0;
}

/* ---------- 描述符 ---------- */

static char *build_ast_descriptor(Sema *S, const AstMethod *m) {
    char buf[128];
    size_t need = 3;
    for (int i = 0; i < m->param_count; i++) {
        need += strlen(ty_desc(m->params[i].type, buf, sizeof(buf)));
    }
    need += strlen(ty_desc(m->return_type, buf, sizeof(buf)));
    char *out = malloc(need);
    if (!out) return NULL;
    char *p = out;
    *p++ = '(';
    for (int i = 0; i < m->param_count; i++) {
        const char *d = ty_desc(m->params[i].type, buf, sizeof(buf));
        size_t n = strlen(d);
        memcpy(p, d, n);
        p += n;
    }
    *p++ = ')';
    {
        const char *d = ty_desc(m->return_type, buf, sizeof(buf));
        size_t n = strlen(d);
        memcpy(p, d, n);
        p += n;
    }
    *p = '\0';
    (void)S;
    return out;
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

static AstTypeRef ty_from_desc(Sema *S, const char *desc) {
    const char *p = desc ? strchr(desc, ')') : NULL;
    if (!p) return ast_ty_builtin(AST_TY_VOID);
    p++;
    if (*p == 'V') return ast_ty_builtin(AST_TY_VOID);
    if (*p == 'I') return ast_ty_builtin(AST_TY_INT);
    if (*p == 'Z') return ast_ty_builtin(AST_TY_BOOL);
    if (*p == '[' && p[1] == 'I') return ast_ty_builtin(AST_TY_INT_ARRAY);
    if (*p == '[' && p[1] == 'L') return ast_ty_builtin(AST_TY_STRING_ARRAY);
    if (*p == 'L') {
        if (strncmp(p, "Ljava/lang/String;", 18) == 0) {
            return ast_ty_builtin(AST_TY_STRING);
        }
        const char *end = strchr(p, ';');
        if (end && end > p + 1) {
            size_t n = (size_t)(end - p - 1);
            if (n < 200) {
                char name[200];
                memcpy(name, p + 1, n);
                name[n] = 0;
                return ast_ty_object(sema_intern(S, name));
            }
        }
        return ast_ty_object("java/lang/Object");
    }
    return ast_ty_builtin(AST_TY_INT);
}

/* 从 classpath 加载类文件并按名查找方法；成功时 *out_desc 为 malloc 的描述符。 */
static int resolve_external_method(Sema *S, const char *owner, const char *name,
                                   char **out_desc, AstTypeRef *out_ret, int *out_arity) {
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
    *out_ret = ty_from_desc(S, desc);
    *out_arity = desc_arg_count(desc);
    cf_free(&cf);
    free(bytes);
    return 0;
}

static int init_method_params(Sema *S, const AstMethod *m) {
    locals_reset(S);
    if (!m->is_static) {
        AstTypeRef this_ty = ast_ty_object(S->cls ? S->cls->name : NULL);
        if (locals_add(S, "this", this_ty, m->line, m->col) < 0) {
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
    {
        FieldRef fr;
        if (field_lookup(S, S->cls->name, owner, &fr)) return 0;
    }
    char *desc = NULL;
    AstTypeRef ret = ast_ty_builtin(AST_TY_VOID);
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

static AstExpr *synthetic_this_expr(Sema *S, int line, int col) {
    AstExpr *e = ast_alloc_expr();
    if (!e) return NULL;
    e->kind = AST_EX_NAME;
    e->line = line;
    e->col = col;
    e->ty = ast_ty_object(S->cls ? S->cls->name : NULL);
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
            e->ty = ast_ty_builtin(AST_TY_INT);
            return 0;
        case AST_EX_BOOL:
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return 0;
        case AST_EX_STRING:
            e->ty = ast_ty_builtin(AST_TY_STRING);
            return 0;
        case AST_EX_NAME: {
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx >= 0) {
                e->u.name.is_field = 0;
                e->ty = S->locals.types[idx];
                return 0;
            }
            FieldRef fr;
            if (!field_lookup(S, S->cls->name, e->u.name.name, &fr)) {
                fail_at(S, e->line, e->col, "undeclared variable");
                return -1;
            }
            if (!fr.field->is_static) {
                if (!S->method || S->method->is_static) {
                    fail_at(S, e->line, e->col, "instance field in static context");
                    return -1;
                }
                e->u.name.is_field = 2;
            } else {
                e->u.name.is_field = 1;
            }
            e->ty = fr.field->type;
            return 0;
        }
        case AST_EX_NEW_OBJECT:
            if (!e->ty.cls || class_index(S, e->ty.cls) < 0) {
                fail_at(S, e->line, e->col, "unknown class in object creation");
                return -1;
            }
            return 0;
        case AST_EX_FIELD: {
            if (resolve_expr(S, e->u.field.object) != 0) return -1;
            AstTypeRef ot = e->u.field.object->ty;
            FieldRef fr;
            if (ot.kind != AST_TY_OBJECT || !field_lookup(S, ot.cls, e->u.field.name, &fr)) {
                char msg[160];
                snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                         e->u.field.name ? e->u.field.name : "?");
                fail_at(S, e->line, e->col, msg);
                return -1;
            }
            if (fr.field->is_static) {
                fail_at(S, e->line, e->col, "static field accessed through instance");
                return -1;
            }
            e->ty = fr.field->type;
            e->u.field.decl_owner = dup_text(fr.owner->name);
            return 0;
        }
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
            FieldRef fr;
            if (!field_lookup(S, S->cls->name, s->name, &fr)) {
                fail_at(S, s->line, s->col, "assignment to undeclared variable");
                return -1;
            }
            if (!fr.field->is_static) {
                if (!S->method || S->method->is_static) {
                    fail_at(S, s->line, s->col, "instance field in static context");
                    return -1;
                }
                s->name_is_field = 2;
            } else {
                s->name_is_field = 1;
            }
            s->type = fr.field->type;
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
            AstTypeRef arr = S->locals.types[idx];
            if (!ast_ty_is_array(arr)) {
                fail_at(S, s->line, s->col, "subscripted value is not an array");
                return -1;
            }
            s->type = ast_ty_element(arr);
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

static int pass_resolve(Sema *S, AstClass *cl) {
    S->cls = cl;
    if (check_field_table(S, cl) != 0) return -1;
    /* 字段初值在无 locals 环境下解析 */
    locals_reset(S);
    S->method = NULL;
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        if (f->init && resolve_expr(S, f->init) != 0) return -1;
    }
    for (int i = 0; i < cl->method_count; i++) {
        if (resolve_method(S, &cl->methods[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- Typecheck ---------- */

static AstTypeRef type_of(Sema *S, AstExpr *e);
static int typecheck_stmt(Sema *S, AstStmt *s);
static int typecheck_block(Sema *S, AstBlock *b, int push_scope);

static int check_call_args(Sema *S, AstExpr *call, const AstMethod *callee) {
    if (callee->param_count != call->u.call.arg_count) {
        fail_at(S, call->line, call->col, "wrong number of arguments");
        return -1;
    }
    for (int i = 0; i < callee->param_count; i++) {
        AstTypeRef at = call->u.call.args[i]->ty;
        AstTypeRef pt = callee->params[i].type;
        if (!ty_assignable(S, pt, at)) {
            fail_at(S, call->line, call->col, "argument type mismatch");
            return -1;
        }
    }
    return 0;
}

static AstTypeRef type_of(Sema *S, AstExpr *e) {
    if (!e || S->failed) return ast_ty_builtin(AST_TY_VOID);
    switch (e->kind) {
        case AST_EX_INT:
            e->ty = ast_ty_builtin(AST_TY_INT);
            return e->ty;
        case AST_EX_BOOL:
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        case AST_EX_STRING:
            e->ty = ast_ty_builtin(AST_TY_STRING);
            return e->ty;
        case AST_EX_NEW_OBJECT:
            /* 解析期已确定类名 */
            return e->ty;
        case AST_EX_FIELD: {
            AstTypeRef ot = type_of(S, e->u.field.object);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            FieldRef fr;
            if (ot.kind != AST_TY_OBJECT || !field_lookup(S, ot.cls, e->u.field.name, &fr)) {
                char msg[160];
                snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                         e->u.field.name ? e->u.field.name : "?");
                fail_at(S, e->line, e->col, msg);
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (fr.field->is_static) {
                fail_at(S, e->line, e->col, "static field accessed through instance");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = fr.field->type;
            e->u.field.decl_owner = dup_text(fr.owner->name);
            return e->ty;
        }
        case AST_EX_NAME: {
            if (e->u.name.is_field == 1 || e->u.name.is_field == 2) {
                FieldRef fr;
                if (!field_lookup(S, S->cls->name, e->u.name.name, &fr)) {
                    fail_at(S, e->line, e->col, "undeclared variable");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (e->u.name.is_field == 1 && !fr.field->is_static) {
                    fail_at(S, e->line, e->col, "undeclared variable");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (e->u.name.is_field == 2 && fr.field->is_static) {
                    fail_at(S, e->line, e->col, "undeclared variable");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = fr.field->type;
                return e->ty;
            }
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx < 0) {
                fail_at(S, e->line, e->col, "undeclared variable");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = S->locals.types[idx];
            return e->ty;
        }
        case AST_EX_NEG: {
            AstTypeRef t = type_of(S, e->u.operand);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (t.kind != AST_TY_INT) {
                fail_at(S, e->line, e->col, "unary minus requires int");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_INT);
            return e->ty;
        }
        case AST_EX_NOT: {
            type_of(S, e->u.operand);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        }
        case AST_EX_BIN: {
            AstTypeRef l = type_of(S, e->u.bin.lhs);
            AstTypeRef r = type_of(S, e->u.bin.rhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            /* 任一侧是 String 时，+ 是拼接（JLS 15.18.1），结果仍是 String */
            if (l.kind == AST_TY_STRING || r.kind == AST_TY_STRING) {
                if (e->u.bin.op != AST_OP_ADD) {
                    fail_at(S, e->line, e->col,
                            "only + can concatenate strings");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                AstTypeRef other = (l.kind == AST_TY_STRING) ? r : l;
                if (other.kind != AST_TY_STRING && other.kind != AST_TY_INT &&
                    other.kind != AST_TY_BOOL) {
                    fail_at(S, e->line, e->col,
                            "string concatenation requires int, boolean, or String operand");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = ast_ty_builtin(AST_TY_STRING);
                return e->ty;
            }
            if (l.kind != AST_TY_INT || r.kind != AST_TY_INT) {
                fail_at(S, e->line, e->col, "arithmetic requires int operands");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_INT);
            return e->ty;
        }
        case AST_EX_CMP: {
            AstTypeRef l = type_of(S, e->u.cmp.lhs);
            AstTypeRef r = type_of(S, e->u.cmp.rhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (!is_int_type(l) || !is_int_type(r)) {
                fail_at(S, e->line, e->col, "comparison requires numeric operands");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        }
        case AST_EX_LOGIC: {
            type_of(S, e->u.logic.lhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            type_of(S, e->u.logic.rhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        }
        case AST_EX_CALL: {
            for (int i = 0; i < e->u.call.arg_count; i++) {
                type_of(S, e->u.call.args[i]);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            }
            free(e->u.call.desc);
            e->u.call.desc = NULL;

            if (e->u.call.owner) {
                char *desc = NULL;
                AstTypeRef ret = ast_ty_builtin(AST_TY_VOID);
                int arity = -1;
                if (resolve_external_method(S, e->u.call.owner, e->u.call.name,
                                            &desc, &ret, &arity) != 0) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "unknown method '%s.%s'",
                             e->u.call.owner, e->u.call.name);
                    fail_at(S, e->line, e->col, msg);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (arity != e->u.call.arg_count) {
                    free(desc);
                    fail_at(S, e->line, e->col, "wrong number of arguments");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.call.desc = desc;
                e->ty = ret;
                return e->ty;
            }

            if (e->u.call.receiver) {
                AstTypeRef rt = type_of(S, e->u.call.receiver);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                MethodRef mr;
                if (rt.kind != AST_TY_OBJECT ||
                    !method_lookup(S, rt.cls, e->u.call.name, &mr)) {
                    fail_at(S, e->line, e->col, "unknown method call");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (mr.method->is_static) {
                    fail_at(S, e->line, e->col, "static method called on instance");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_call_args(S, e, mr.method) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.call.decl_owner = dup_text(mr.owner->name);
                e->u.call.desc = build_ast_descriptor(S, mr.method);
                if (!e->u.call.desc) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = mr.method->return_type;
                return e->ty;
            }

            MethodRef mr;
            if (!method_lookup(S, S->cls->name, e->u.call.name, &mr)) {
                fail_at(S, e->line, e->col, "unknown method call");
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (!mr.method->is_static) {
                if (!S->method || S->method->is_static) {
                    fail_at(S, e->line, e->col, "instance method call from static context");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.call.receiver = synthetic_this_expr(S, e->line, e->col);
                if (!e->u.call.receiver) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }
            if (check_call_args(S, e, mr.method) != 0) {
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->u.call.decl_owner = dup_text(mr.owner->name);
            e->u.call.desc = build_ast_descriptor(S, mr.method);
            if (!e->u.call.desc) {
                fail_at(S, e->line, e->col, "out of memory");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = mr.method->return_type;
            return e->ty;
        }
        case AST_EX_NEW_ARRAY: {
            AstTypeRef size_ty = type_of(S, e->u.new_array.size);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (size_ty.kind != AST_TY_INT) {
                fail_at(S, e->line, e->col, "array size must be int");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = e->u.new_array.elem_type.kind == AST_TY_INT
                        ? ast_ty_builtin(AST_TY_INT_ARRAY)
                        : ast_ty_builtin(AST_TY_STRING_ARRAY);
            return e->ty;
        }
        case AST_EX_ARRAY_LOAD: {
            AstTypeRef arr = type_of(S, e->u.at.array);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (!ast_ty_is_array(arr)) {
                fail_at(S, e->line, e->col, "subscripted value is not an array");
                return ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef idx = type_of(S, e->u.at.index);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (idx.kind != AST_TY_INT) {
                fail_at(S, e->line, e->col, "array index must be int");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_element(arr);
            return e->ty;
        }
        case AST_EX_ARRAY_LENGTH: {
            AstTypeRef arr = type_of(S, e->u.operand);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (!ast_ty_is_array(arr)) {
                fail_at(S, e->line, e->col, ".length requires an array");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_INT);
            return e->ty;
        }
        default:
            fail_at(S, e->line, e->col, "unsupported expression");
            return ast_ty_builtin(AST_TY_VOID);
    }
}

static int typecheck_stmt(Sema *S, AstStmt *s) {
    if (!s || S->failed) return S->failed ? -1 : 0;
    switch (s->kind) {
        case AST_ST_PRINT: {
            AstTypeRef t = type_of(S, s->expr);
            if (S->failed) return -1;
            if (t.kind != AST_TY_INT && t.kind != AST_TY_BOOL &&
                t.kind != AST_TY_STRING && t.kind != AST_TY_OBJECT) {
                fail_at(S, s->line, s->col, "println requires int, boolean or String");
                return -1;
            }
            return 0;
        }
        case AST_ST_RETURN: {
            AstTypeRef want = S->method ? S->method->return_type
                                        : ast_ty_builtin(AST_TY_VOID);
            if (!s->expr) {
                if (want.kind != AST_TY_VOID) {
                    fail_at(S, s->line, s->col, "return value required");
                    return -1;
                }
                return 0;
            }
            AstTypeRef got = type_of(S, s->expr);
            if (S->failed) return -1;
            if (want.kind == AST_TY_VOID) {
                fail_at(S, s->line, s->col, "void method cannot return a value");
                return -1;
            }
            if (!ty_assignable(S, want, got)) {
                fail_at(S, s->line, s->col, "return type mismatch");
                return -1;
            }
            return 0;
        }
        case AST_ST_EXPR:
            type_of(S, s->expr);
            return S->failed ? -1 : 0;
        case AST_ST_DECL: {
            AstTypeRef got = type_of(S, s->expr);
            if (S->failed) return -1;
            if (s->type.kind == AST_TY_VOID) {
                fail_at(S, s->line, s->col, "variable type cannot be void");
                return -1;
            }
            if (!ty_assignable(S, s->type, got)) {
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
            } else {
                FieldRef fr;
                if (!field_lookup(S, S->cls->name, s->name, &fr)) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                if (s->name_is_field == 1 && !fr.field->is_static) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                if (s->name_is_field == 2 && fr.field->is_static) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                s->type = fr.field->type;
            }
            AstTypeRef got = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, got)) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            return 0;
        }
        case AST_ST_FIELD_STORE: {
            AstTypeRef ot = type_of(S, s->object);
            if (S->failed) return -1;
            FieldRef fr;
            if (ot.kind != AST_TY_OBJECT || !field_lookup(S, ot.cls, s->name, &fr)) {
                fail_at(S, s->line, s->col, "unknown instance field");
                return -1;
            }
            if (fr.field->is_static) {
                fail_at(S, s->line, s->col, "static field accessed through instance");
                return -1;
            }
            s->type = fr.field->type;
            s->field_owner = dup_text(fr.owner->name);
            AstTypeRef got = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, got)) {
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
            AstTypeRef arr = S->locals.types[idx];
            if (!ast_ty_is_array(arr)) {
                fail_at(S, s->line, s->col, "subscripted value is not an array");
                return -1;
            }
            s->type = ast_ty_element(arr);
            AstTypeRef index_t = type_of(S, s->index);
            if (S->failed) return -1;
            if (index_t.kind != AST_TY_INT) {
                fail_at(S, s->line, s->col, "array index must be int");
                return -1;
            }
            AstTypeRef val = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, val)) {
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

static int pass_typecheck(Sema *S, AstClass *cl) {
    S->cls = cl;
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (strcmp(m->name, "main") == 0 && !m->is_static) {
            fail_at(S, m->line, m->col, "main must be static");
            return -1;
        }
    }
    locals_reset(S);
    S->method = NULL;
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        if (!f->init) continue;
        AstTypeRef got = type_of(S, f->init);
        if (S->failed) return -1;
        if (!ty_assignable(S, f->type, got)) {
            fail_at(S, f->line, f->col, "field initializer type mismatch");
            return -1;
        }
    }
    for (int i = 0; i < cl->method_count; i++) {
        if (typecheck_method(S, &cl->methods[i]) != 0) return -1;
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

static int pass_returns(Sema *S, AstClass *cl) {
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (m->return_type.kind == AST_TY_VOID) continue;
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

    S.class_count = program->class_count;
    if (S.class_count > 0) {
        S.classes = calloc((size_t)S.class_count, sizeof(*S.classes));
        if (!S.classes) return -1;
        for (int i = 0; i < S.class_count; i++) {
            S.classes[i].decl = &program->classes[i];
            S.classes[i].super = -1;
        }
    }

    int rc = -1;
    if (check_class_table(&S, program) != 0) goto done;
    for (int i = 0; i < program->class_count; i++) {
        if (pass_resolve(&S, &program->classes[i]) != 0) goto done;
        if (pass_typecheck(&S, &program->classes[i]) != 0) goto done;
        if (pass_returns(&S, &program->classes[i]) != 0) goto done;
    }
    rc = S.failed ? -1 : 0;
done:
    locals_free(&S);
    free(S.classes);
    return rc;
}
