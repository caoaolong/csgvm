#include "lombok.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 小工具：字符串与 AST 节点构造                                      */
/* ------------------------------------------------------------------ */

static char *lstrdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static __attribute__((unused)) int lends_with(const char *s, const char *suf) {
    if (!s || !suf) return 0;
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}

static int lstarts_with(const char *s, const char *pre) {
    if (!s || !pre) return 0;
    return strncmp(s, pre, strlen(pre)) == 0;
}

static const char *lbasename(const char *s) {
    if (!s) return "";
    const char *p = s;
    for (const char *q = s; *q; q++)
        if (*q == '.' || *q == '/' || *q == '$') p = q + 1;
    return p;
}

static char *lcapitalize(const char *s) {
    if (!s) return lstrdup("");
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    if (n > 0 && p[0] >= 'a' && p[0] <= 'z') p[0] = (char)(p[0] - 32);
    return p;
}

static char *ldot_class_name(const char *raw) {
    /* 类字面量：Outer$Nested 写成点分形式，交给 names.c 解析为二进制名。 */
    char *p = lstrdup(raw ? raw : "");
    if (p)
        for (char *q = p; *q; q++)
            if (*q == '$') *q = '.';
    return p;
}

static AstExpr *lexpr(AstExprKind k, int line, int col) {
    AstExpr *e = ast_alloc_expr();
    if (!e) return NULL;
    e->kind = k;
    e->line = line;
    e->col = col;
    e->ty = ast_ty_builtin(AST_TY_VOID);
    return e;
}

static AstExpr *lname_expr(const char *name, int line, int col) {
    AstExpr *e = lexpr(AST_EX_NAME, line, col);
    if (!e) return NULL;
    e->u.name.name = lstrdup(name);
    if (!e->u.name.name) return NULL;
    return e;
}

static AstExpr *lint_expr(int v, int line, int col) {
    AstExpr *e = lexpr(AST_EX_INT, line, col);
    if (e) e->u.int_value = v;
    return e;
}

static AstExpr *lbool_expr(int v, int line, int col) {
    AstExpr *e = lexpr(AST_EX_BOOL, line, col);
    if (e) e->u.int_value = v ? 1 : 0;
    return e;
}

static AstExpr *lstr_expr(const char *s, int line, int col) {
    AstExpr *e = lexpr(AST_EX_STRING, line, col);
    if (!e) return NULL;
    e->u.string = lstrdup(s ? s : "");
    if (!e->u.string) return NULL;
    return e;
}

static AstExpr *lnull_expr(int line, int col) {
    return lexpr(AST_EX_NULL, line, col);
}

static AstExpr *lthis_expr(int line, int col) {
    return lname_expr("this", line, col);
}

static AstExpr *lsuper_expr(int line, int col) {
    return lexpr(AST_EX_SUPER, line, col);
}

static AstExpr *lfield_expr(AstExpr *obj, const char *name,
                            AstTypeRef ty, int line, int col) {
    AstExpr *e = lexpr(AST_EX_FIELD, line, col);
    if (!e) return NULL;
    e->u.field.object = obj;
    e->u.field.name = lstrdup(name);
    if (!e->u.field.name) return NULL;
    e->ty = ty;
    return e;
}

static AstExpr *lthis_field(const char *name, AstTypeRef ty, int line, int col) {
    return lfield_expr(lthis_expr(line, col), name, ty, line, col);
}

static AstExpr *lcall_expr(AstExpr *recv, const char *name,
                           AstExpr **args, int argc, int line, int col) {
    AstExpr *e = lexpr(AST_EX_CALL, line, col);
    if (!e) return NULL;
    e->u.call.receiver = recv;
    e->u.call.name = lstrdup(name);
    e->u.call.varargs_pack_from = -1;
    if (!e->u.call.name) return NULL;
    if (argc > 0) {
        e->u.call.args = calloc((size_t)argc, sizeof(AstExpr *));
        if (!e->u.call.args) return NULL;
        for (int i = 0; i < argc; i++) e->u.call.args[i] = args[i];
        e->u.call.arg_count = argc;
    }
    return e;
}

static AstExpr *lcall1(AstExpr *recv, const char *name, AstExpr *a,
                       int line, int col) {
    AstExpr *args[1] = { a };
    return lcall_expr(recv, name, args, 1, line, col);
}

static AstExpr *lstatic_call(const char *owner, const char *name,
                             AstExpr **args, int argc, int line, int col) {
    AstExpr *e = lcall_expr(NULL, name, args, argc, line, col);
    if (!e) return NULL;
    e->u.call.owner = lstrdup(owner);
    if (!e->u.call.owner) return NULL;
    e->u.call.invoke_kind = AST_CALL_STATIC;
    return e;
}

static AstExpr *lnew_expr(const char *cls, const char *type_args,
                          AstExpr **args, int argc, int line, int col) {
    AstExpr *e = lexpr(AST_EX_NEW_OBJECT, line, col);
    if (!e) return NULL;
    e->u.new_object.cls = lstrdup(cls);
    e->u.new_object.type_args = type_args ? lstrdup(type_args) : NULL;
    e->ty = ast_ty_object(cls);
    if (!e->u.new_object.cls) return NULL;
    if (argc > 0) {
        e->u.new_object.args = calloc((size_t)argc, sizeof(AstExpr *));
        if (!e->u.new_object.args) return NULL;
        for (int i = 0; i < argc; i++) e->u.new_object.args[i] = args[i];
        e->u.new_object.arg_count = argc;
    }
    return e;
}

static AstExpr *lbin_expr(AstBinOp op, AstExpr *l, AstExpr *r,
                          int line, int col) {
    AstExpr *e = lexpr(AST_EX_BIN, line, col);
    if (!e) return NULL;
    e->u.bin.op = op;
    e->u.bin.lhs = l;
    e->u.bin.rhs = r;
    return e;
}

static AstExpr *lcmp_expr(AstCmpOp op, AstExpr *l, AstExpr *r,
                          int line, int col) {
    AstExpr *e = lexpr(AST_EX_CMP, line, col);
    if (!e) return NULL;
    e->u.cmp.op = op;
    e->u.cmp.lhs = l;
    e->u.cmp.rhs = r;
    e->ty = ast_ty_builtin(AST_TY_BOOL);
    return e;
}

static AstExpr *llogic_expr(AstLogicOp op, AstExpr *l, AstExpr *r,
                            int line, int col) {
    AstExpr *e = lexpr(AST_EX_LOGIC, line, col);
    if (!e) return NULL;
    e->u.logic.op = op;
    e->u.logic.lhs = l;
    e->u.logic.rhs = r;
    e->ty = ast_ty_builtin(AST_TY_BOOL);
    return e;
}

static AstExpr *lcond_expr(AstExpr *cond, AstExpr *te, AstExpr *ee,
                           int line, int col) {
    AstExpr *e = lexpr(AST_EX_COND, line, col);
    if (!e) return NULL;
    e->u.cond.cond = cond;
    e->u.cond.then_expr = te;
    e->u.cond.else_expr = ee;
    return e;
}

static AstExpr *lnot_expr(AstExpr *op, int line, int col) {
    AstExpr *e = lexpr(AST_EX_NOT, line, col);
    if (!e) return NULL;
    e->u.operand = op;
    e->ty = ast_ty_builtin(AST_TY_BOOL);
    return e;
}

static AstExpr *lcast_expr(AstExpr *op, const char *type_name,
                           AstTypeRef ty, int line, int col) {
    AstExpr *e = lexpr(AST_EX_CAST, line, col);
    if (!e) return NULL;
    e->u.typeop.operand = op;
    e->u.typeop.type_name = lstrdup(type_name);
    e->ty = ty;
    if (!e->u.typeop.type_name) return NULL;
    return e;
}

static AstExpr *linstanceof_expr(AstExpr *op, const char *type_name,
                                 int line, int col) {
    AstExpr *e = lexpr(AST_EX_INSTANCEOF, line, col);
    if (!e) return NULL;
    e->u.typeop.operand = op;
    e->u.typeop.type_name = lstrdup(type_name);
    e->ty = ast_ty_builtin(AST_TY_BOOL);
    if (!e->u.typeop.type_name) return NULL;
    return e;
}

static AstExpr *lclass_lit(const char *raw_name, int line, int col) {
    AstExpr *e = lexpr(AST_EX_CLASS_LIT, line, col);
    if (!e) return NULL;
    char *dotted = ldot_class_name(raw_name);
    if (!dotted) return NULL;
    e->u.class_lit.binary_name = dotted;
    e->ty = ast_ty_builtin(AST_TY_VOID);
    return e;
}

static AstStmt *lstmt_new(AstStmtKind kind, int line, int col) {
    AstStmt *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = kind;
    s->line = line;
    s->col = col;
    return s;
}

static int block_add(AstBlock *b, AstStmt *s) {
    if (!s) return -1;
    AstStmt *items = realloc(b->items, (size_t)(b->count + 1) * sizeof(*items));
    if (!items) { free(s); return -1; }
    b->items = items;
    b->items[b->count++] = *s;
    free(s);
    return 0;
}

/* ------------------------------------------------------------------ */
/* 注解识别与过滤                                                     */
/* ------------------------------------------------------------------ */

/* 判断注解的限定名是否来自 lombok（优先显式 import，再按需 import）。 */
static int anno_is_lombok(AstProgram *p, const AstAnno *a) {
    if (!p || !a || !a->type_name || !a->type_name[0]) return 0;
    const char *tn = a->type_name;
    if (strchr(tn, '.'))
        return lstarts_with(tn, "lombok.");
    const char *simple = lbasename(tn);
    int explicit_seen = 0;
    int explicit_lombok = 0;
    int wildcard_lombok = 0;
    for (int i = 0; i < p->import_count; i++) {
        const AstImport *im = &p->imports[i];
        if (!im->name || im->is_static) continue;
        if (!im->is_wildcard) {
            if (strcmp(lbasename(im->name), simple) == 0) {
                explicit_seen = 1;
                if (lstarts_with(im->name, "lombok.")) explicit_lombok = 1;
            }
        } else {
            const char *w = im->name;
            if (strcmp(w, "lombok") == 0 || lstarts_with(w, "lombok."))
                wildcard_lombok = 1;
        }
    }
    if (explicit_seen) return explicit_lombok;
    return wildcard_lombok;
}

static AstAnno *find_anno(AstProgram *p, AstAnno **list, int count,
                          const char *simple) {
    if (!p || !list) return NULL;
    for (int i = 0; i < count; i++) {
        AstAnno *a = list[i];
        if (!a || !a->type_name) continue;
        if (strcmp(lbasename(a->type_name), simple) != 0) continue;
        if (anno_is_lombok(p, a)) return a;
    }
    return NULL;
}

static AstAnnoValue *anno_elem(AstAnno *a, const char *name) {
    if (!a || !a->elems || !name) return NULL;
    for (int i = 0; i < a->elem_count; i++) {
        if (a->elems[i].name && strcmp(a->elems[i].name, name) == 0)
            return a->elems[i].value;
    }
    return NULL;
}

static int anno_bool_arg(AstAnno *a, const char *name, int def) {
    AstAnnoValue *v = anno_elem(a, name);
    if (!v) return def;
    if (v->kind == 3) return v->i != 0;
    if (v->expr) {
        if (v->expr->kind == AST_EX_BOOL) return v->expr->u.int_value != 0;
        if (v->expr->kind == AST_EX_INT) return v->expr->u.int_value != 0;
    }
    return def;
}

static const char *anno_enum_arg(AstAnno *a, const char *name) {
    AstAnnoValue *v = anno_elem(a, name);
    if (!v) return NULL;
    if (v->kind == 11 && v->name) return v->name;
    if (v->expr) {
        if (v->expr->kind == AST_EX_FIELD && v->expr->u.field.name)
            return v->expr->u.field.name;
        if (v->expr->kind == AST_EX_NAME && v->expr->u.name.name)
            return v->expr->u.name.name;
    }
    return NULL;
}

static int access_from_lombok(const char *s, int def) {
    if (!s) return def;
    if (strcmp(s, "PRIVATE") == 0) return AST_ACCESS_PRIVATE;
    if (strcmp(s, "PROTECTED") == 0) return AST_ACCESS_PROTECTED;
    if (strcmp(s, "PUBLIC") == 0) return AST_ACCESS_PUBLIC;
    if (strcmp(s, "PACKAGE") == 0) return AST_ACCESS_PACKAGE;
    if (strcmp(s, "NONE") == 0) return def;
    return def;
}

static void filter_lombok_annos(AstProgram *p, AstAnno ***list, int *count) {
    if (!p || !list || !*list || !count || *count <= 0) return;
    AstAnno **arr = *list;
    int w = 0;
    for (int i = 0; i < *count; i++) {
        if (arr[i] && anno_is_lombok(p, arr[i])) continue;
        arr[w++] = arr[i];
    }
    *count = w;
}

/* ------------------------------------------------------------------ */
/* 类/方法/字段辅助                                                   */
/* ------------------------------------------------------------------ */

static int is_array_kind(AstType t) {
    switch (t) {
        case AST_TY_STRING_ARRAY: case AST_TY_INT_ARRAY:
        case AST_TY_BYTE_ARRAY: case AST_TY_CHAR_ARRAY:
        case AST_TY_SHORT_ARRAY: case AST_TY_LONG_ARRAY:
        case AST_TY_FLOAT_ARRAY: case AST_TY_DOUBLE_ARRAY:
        case AST_TY_BOOL_ARRAY: case AST_TY_REF_ARRAY:
        case AST_TY_STRING_ARRAY2: case AST_TY_INT_ARRAY2:
        case AST_TY_BYTE_ARRAY2: case AST_TY_CHAR_ARRAY2:
        case AST_TY_SHORT_ARRAY2: case AST_TY_LONG_ARRAY2:
        case AST_TY_FLOAT_ARRAY2: case AST_TY_DOUBLE_ARRAY2:
        case AST_TY_BOOL_ARRAY2: case AST_TY_REF_ARRAY2:
        case AST_TY_STRING_ARRAY3: case AST_TY_INT_ARRAY3:
        case AST_TY_BYTE_ARRAY3: case AST_TY_CHAR_ARRAY3:
        case AST_TY_SHORT_ARRAY3: case AST_TY_LONG_ARRAY3:
        case AST_TY_FLOAT_ARRAY3: case AST_TY_DOUBLE_ARRAY3:
        case AST_TY_BOOL_ARRAY3: case AST_TY_REF_ARRAY3:
            return 1;
        default:
            return 0;
    }
}

static int is_primitive_kind(AstType t) {
    switch (t) {
        case AST_TY_BYTE: case AST_TY_SHORT: case AST_TY_CHAR:
        case AST_TY_INT: case AST_TY_LONG: case AST_TY_FLOAT:
        case AST_TY_DOUBLE: case AST_TY_BOOL:
            return 1;
        default:
            return 0;
    }
}

static int type_ref_same(AstTypeRef a, AstTypeRef b) {
    if (a.kind != b.kind) return 0;
    if (a.kind == AST_TY_OBJECT || a.kind == AST_TY_REF_ARRAY ||
        a.kind == AST_TY_REF_ARRAY2 || a.kind == AST_TY_REF_ARRAY3) {
        if (!a.cls || !b.cls) return a.cls == b.cls;
        return strcmp(a.cls, b.cls) == 0;
    }
    return 1;
}

static AstMethod *class_add_method(AstClass *cl) {
    AstMethod *ms = realloc(cl->methods,
                            (size_t)(cl->method_count + 1) * sizeof(*ms));
    if (!ms) return NULL;
    cl->methods = ms;
    AstMethod *m = &cl->methods[cl->method_count++];
    memset(m, 0, sizeof(*m));
    m->line = cl->line;
    m->col = cl->col;
    return m;
}

static AstField *class_add_field(AstClass *cl) {
    AstField *fs = realloc(cl->fields,
                           (size_t)(cl->field_count + 1) * sizeof(*fs));
    if (!fs) return NULL;
    cl->fields = fs;
    AstField *f = &cl->fields[cl->field_count++];
    memset(f, 0, sizeof(*f));
    f->line = cl->line;
    f->col = cl->col;
    return f;
}

static int class_has_method(const AstClass *cl, const char *name,
                            int is_ctor, int param_count) {
    if (!cl) return 0;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (!m->name) continue;
        if (!!m->is_ctor != !!is_ctor) continue;
        if (!is_ctor && strcmp(m->name, name) != 0) continue;
        if (param_count >= 0 && m->param_count != param_count) continue;
        return 1;
    }
    return 0;
}

static int class_has_any_ctor(const AstClass *cl) {
    if (!cl) return 0;
    for (int i = 0; i < cl->method_count; i++)
        if (cl->methods[i].is_ctor) return 1;
    return 0;
}

static int ctor_with_fields_exists(const AstClass *cl,
                                   const int *fidx, int n) {
    int off = cl->is_enum ? 2 : 0;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (!m->is_ctor || m->param_count != n + off) continue;
        int same = 1;
        for (int k = 0; k < n; k++) {
            if (!type_ref_same(m->params[k + off].type,
                               cl->fields[fidx[k]].type)) {
                same = 0;
                break;
            }
        }
        if (same) return 1;
    }
    return 0;
}

/* parser 的类/方法 type_params 保存为源码摘要 "< T >"；AstTypeRef.type_args
   和 new_object.type_args 需要的是不带尖括号的实参文本 "T" / "K, V"。
   这里只保留类型变量名，丢弃上界和形参列表中的空格。 */
static char *type_params_to_args(const char *tp) {
    if (!tp) return NULL;
    const char *p = tp;
    while (*p == ' ' || *p == '\t' || *p == '<') p++;
    size_t cap = strlen(p) + 8, used = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    int first = 1;
    while (*p && *p != '>') {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p || *p == '>') break;
        const char *st = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '>' &&
               *p != '&')
            p++;
        size_t len = (size_t)(p - st);
        if (len > 0) {
            if (!first) {
                if (used + 2 > cap) { cap *= 2; out = realloc(out, cap); }
                if (!out) return NULL;
                out[used++] = ',';
                out[used++] = ' ';
            }
            if (used + len + 1 > cap) {
                char *nb = realloc(out, (used + len + 1) * 2);
                if (!nb) { free(out); return NULL; }
                out = nb;
                cap = (used + len + 1) * 2;
            }
            memcpy(out + used, st, len);
            used += len;
            first = 0;
        }
        /* 跳过上界直到下一个顶层逗号 */
        int depth = 0;
        while (*p && *p != '>') {
            if (*p == '<' || *p == '(') depth++;
            else if (*p == '>' ) { if (depth == 0) break; depth--; }
            else if (*p == ')') depth--;
            if (*p == ',' && depth == 0) break;
            p++;
        }
    }
    out[used] = 0;
    if (used == 0) { free(out); return NULL; }
    return out;
}

static AstTypeRef copy_type(AstTypeRef t) {
    AstTypeRef r = t;
    r.cls = t.cls ? lstrdup(t.cls) : NULL;
    r.type_args = t.type_args ? lstrdup(t.type_args) : NULL;
    r.sig = NULL;
    return r;
}

static AstTypeRef class_self_type(const AstClass *cl) {
    AstTypeRef t = ast_ty_object(cl->name ? lstrdup(cl->name) : NULL);
    if (cl->type_params && cl->type_params[0])
        t.type_args = type_params_to_args(cl->type_params);
    return t;
}

static char *getter_name(const AstField *f) {
    const char *n = f->name ? f->name : "";
    if (f->type.kind == AST_TY_BOOL) {
        if (strlen(n) > 2 && n[0] == 'i' && n[1] == 's' &&
            n[2] >= 'A' && n[2] <= 'Z')
            return lstrdup(n);
        char *cap = lcapitalize(n);
        if (!cap) return NULL;
        size_t len = strlen(cap);
        char *r = malloc(len + 3);
        if (!r) { free(cap); return NULL; }
        memcpy(r, "is", 2);
        memcpy(r + 2, cap, len + 1);
        free(cap);
        return r;
    }
    char *cap = lcapitalize(n);
    if (!cap) return NULL;
    size_t len = strlen(cap);
    char *r = malloc(len + 4);
    if (!r) { free(cap); return NULL; }
    memcpy(r, "get", 3);
    memcpy(r + 3, cap, len + 1);
    free(cap);
    return r;
}

static char *setter_name(const AstField *f) {
    char *cap = lcapitalize(f->name ? f->name : "");
    if (!cap) return NULL;
    size_t len = strlen(cap);
    char *r = malloc(len + 4);
    if (!r) { free(cap); return NULL; }
    memcpy(r, "set", 3);
    memcpy(r + 3, cap, len + 1);
    free(cap);
    return r;
}

/* ------------------------------------------------------------------ */
/* @Cleanup：把局部声明改写成 try-with-resources                       */
/* ------------------------------------------------------------------ */

static void cleanup_transform_block(AstBlock *b);

static void cleanup_transform_stmt(AstStmt *s) {
    if (!s) return;
    switch (s->kind) {
        case AST_ST_IF:
            cleanup_transform_block(&s->then_block);
            cleanup_transform_block(&s->else_block);
            break;
        case AST_ST_WHILE:
        case AST_ST_DO:
        case AST_ST_SYNC:
            cleanup_transform_block(&s->then_block);
            break;
        case AST_ST_BLOCK:
            cleanup_transform_block(&s->then_block);
            break;
        case AST_ST_FOR:
            if (s->for_init) cleanup_transform_stmt(s->for_init);
            cleanup_transform_block(&s->for_body);
            if (s->for_update) cleanup_transform_stmt(s->for_update);
            break;
        case AST_ST_TRY:
            cleanup_transform_block(&s->try_block);
            for (int i = 0; i < s->catch_count; i++)
                cleanup_transform_block(&s->catches[i].body);
            if (s->has_finally) cleanup_transform_block(&s->finally_block);
            break;
        case AST_ST_SWITCH:
            for (int i = 0; i < s->case_count; i++)
                cleanup_transform_block(&s->cases[i].body);
            break;
        case AST_ST_LABEL:
            cleanup_transform_stmt(s->labeled_stmt);
            break;
        default:
            break;
    }
}

static void cleanup_transform_block(AstBlock *b) {
    if (!b || b->count <= 0 || !b->items) return;
    for (int i = 0; i < b->count; i++) {
        AstStmt *s = &b->items[i];
        if (s->kind == AST_ST_DECL && s->is_cleanup && s->expr) {
            int line = s->line, col = s->col;
            AstStmt *tr = lstmt_new(AST_ST_TRY, line, col);
            if (!tr) return;
            tr->resources = calloc(1, sizeof(AstResource));
            if (!tr->resources) { free(tr); return; }
            tr->resource_count = 1;
            tr->resources[0].type = s->type;
            tr->resources[0].var_name = lstrdup(s->name ? s->name : "");
            tr->resources[0].init = s->expr;
            tr->resources[0].line = line;
            tr->resources[0].col = col;
            int rest = b->count - i - 1;
            if (rest > 0) {
                tr->try_block.items = malloc((size_t)rest * sizeof(AstStmt));
                if (!tr->try_block.items) { free(tr->resources); free(tr); return; }
                for (int k = 0; k < rest; k++)
                    tr->try_block.items[k] = b->items[i + 1 + k];
                tr->try_block.count = rest;
            }
            AstStmt *new_items = malloc((size_t)(i + 1) * sizeof(AstStmt));
            if (!new_items) { free(tr->try_block.items); free(tr->resources); free(tr); return; }
            for (int k = 0; k < i; k++) new_items[k] = b->items[k];
            new_items[i] = *tr;
            free(tr); /* 内容已转移到 new_items */
            AstStmt *old_items = b->items;
            b->items = new_items;
            b->count = i + 1;
            free(old_items); /* 声明节点与后续节点已转移，不能递归释放 */
            cleanup_transform_block(&b->items[i].try_block);
            return;
        }
        cleanup_transform_stmt(s);
    }
}

/* ------------------------------------------------------------------ */
/* equals / hashCode / toString                                       */
/* ------------------------------------------------------------------ */

static AstExpr *eq_field_expr(AstField *f, int line, int col) {
    if (is_primitive_kind(f->type.kind) || is_array_kind(f->type.kind)) {
        AstExpr *a = lthis_field(f->name, f->type, line, col);
        AstExpr *b = lfield_expr(lname_expr("other", line, col), f->name,
                                 f->type, line, col);
        return lcmp_expr(AST_CMP_EQ, a, b, line, col);
    }
    /* 引用字段：a == null ? b == null : a.equals(b) */
    AstExpr *a1 = lthis_field(f->name, f->type, line, col);
    AstExpr *cond = lcmp_expr(AST_CMP_EQ, a1, lnull_expr(line, col), line, col);
    AstExpr *b1 = lfield_expr(lname_expr("other", line, col), f->name,
                              f->type, line, col);
    AstExpr *te = lcmp_expr(AST_CMP_EQ, b1, lnull_expr(line, col), line, col);
    AstExpr *a2 = lthis_field(f->name, f->type, line, col);
    AstExpr *b2 = lfield_expr(lname_expr("other", line, col), f->name,
                              f->type, line, col);
    AstExpr *call = lcall1(a2, "equals", b2, line, col);
    return lcond_expr(cond, te, call, line, col);
}

static AstExpr *hash_field_expr(AstField *f, int line, int col) {
    if (f->type.kind == AST_TY_BOOL) {
        AstExpr *v = lthis_field(f->name, f->type, line, col);
        return lcond_expr(v, lint_expr(1231, line, col),
                          lint_expr(1237, line, col), line, col);
    }
    if (is_primitive_kind(f->type.kind)) {
        AstExpr *v = lthis_field(f->name, f->type, line, col);
        if (f->type.kind == AST_TY_INT || f->type.kind == AST_TY_BYTE ||
            f->type.kind == AST_TY_SHORT || f->type.kind == AST_TY_CHAR)
            return v;
        return lcast_expr(v, "int", ast_ty_builtin(AST_TY_INT), line, col);
    }
    AstExpr *v = lthis_field(f->name, f->type, line, col);
    AstExpr *isn = lcmp_expr(AST_CMP_EQ, v, lnull_expr(line, col), line, col);
    AstExpr *v2 = lthis_field(f->name, f->type, line, col);
    if (is_array_kind(f->type.kind)) {
        AstTypeRef objty = ast_ty_object("java/lang/Object");
        v2 = lcast_expr(v2, "java.lang.Object", objty, line, col);
    }
    AstExpr *hc = lcall_expr(v2, "hashCode", NULL, 0, line, col);
    return lcond_expr(isn, lint_expr(0, line, col), hc, line, col);
}

static __attribute__((unused)) AstExpr *tostring_field_expr(AstField *f, int line, int col) {
    AstExpr *v = lthis_field(f->name, f->type, line, col);
    int is_string_ty = f->type.kind == AST_TY_STRING ||
        (f->type.kind == AST_TY_OBJECT && f->type.cls &&
         (strcmp(f->type.cls, "java/lang/String") == 0 ||
          strcmp(f->type.cls, "String") == 0 ||
          strcmp(f->type.cls, "java.lang.String") == 0));
    if (!is_primitive_kind(f->type.kind) && !is_string_ty) {
        AstExpr *nul = lcmp_expr(AST_CMP_EQ, v, lnull_expr(line, col), line, col);
        AstExpr *v2 = lthis_field(f->name, f->type, line, col);
        if (is_array_kind(f->type.kind)) {
            AstTypeRef objty = ast_ty_object("java/lang/Object");
            v2 = lcast_expr(v2, "java.lang.Object", objty, line, col);
        }
        AstExpr *call = lcall_expr(v2, "toString", NULL, 0, line, col);
        return lcond_expr(nul, lstr_expr("null", line, col), call, line, col);
    }
    return v;
}

static void gen_equals_hash_tostring(AstClass *cl, int gen_equals,
                                     int gen_tostring, int call_super,
                                     int line, int col) {
    /* equals(Object) */
    if (gen_equals && !class_has_method(cl, "equals", 0, 1)) {
        AstMethod *m = class_add_method(cl);
        if (m) {
            m->name = lstrdup("equals");
            m->return_type = ast_ty_builtin(AST_TY_BOOL);
            m->access = AST_ACCESS_PUBLIC;
            m->params = calloc(1, sizeof(AstParam));
            if (m->params) {
                m->param_count = 1;
                m->params[0].name = lstrdup("o");
                m->params[0].type = ast_ty_object("java/lang/Object");
            }
            AstStmt *s1 = lstmt_new(AST_ST_IF, line, col);
            s1->expr = lcmp_expr(AST_CMP_EQ, lthis_expr(line, col),
                                 lname_expr("o", line, col), line, col);
            AstStmt *r1 = lstmt_new(AST_ST_RETURN, line, col);
            r1->expr = lbool_expr(1, line, col);
            block_add(&s1->then_block, r1);
            block_add(&m->body, s1);

            AstStmt *s2 = lstmt_new(AST_ST_IF, line, col);
            AstExpr *inst = linstanceof_expr(lname_expr("o", line, col),
                                              cl->name, line, col);
            s2->expr = lnot_expr(inst, line, col);
            AstStmt *r2 = lstmt_new(AST_ST_RETURN, line, col);
            r2->expr = lbool_expr(0, line, col);
            block_add(&s2->then_block, r2);
            block_add(&m->body, s2);

            AstTypeRef rty = class_self_type(cl);
            AstStmt *decl = lstmt_new(AST_ST_DECL, line, col);
            decl->type = rty;
            decl->name = lstrdup("other");
            decl->expr = lcast_expr(lname_expr("o", line, col), cl->name,
                                    rty, line, col);
            block_add(&m->body, decl);

            if (call_super && cl->super_name && cl->super_name[0] &&
                strcmp(cl->super_name, "java/lang/Object") != 0 &&
                strcmp(cl->super_name, "java.lang.Object") != 0 &&
                strcmp(cl->super_name, "Object") != 0) {
                AstExpr *supcall = lcall1(lsuper_expr(line, col), "equals",
                                          lname_expr("o", line, col), line, col);
                AstStmt *si = lstmt_new(AST_ST_IF, line, col);
                si->expr = lnot_expr(supcall, line, col);
                AstStmt *sr = lstmt_new(AST_ST_RETURN, line, col);
                sr->expr = lbool_expr(0, line, col);
                block_add(&si->then_block, sr);
                block_add(&m->body, si);
            }

            AstExpr *all = NULL;
            for (int k = 0; k < cl->field_count; k++) {
                AstField *f = &cl->fields[k];
                if (f->is_static || !f->name) continue;
                AstExpr *eq = eq_field_expr(f, line, col);
                all = all ? llogic_expr(AST_LOGI_AND, all, eq, line, col) : eq;
            }
            if (!all) all = lbool_expr(1, line, col);
            AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
            ret->expr = all;
            block_add(&m->body, ret);
        }
    }

    /* hashCode() */
    if (gen_equals && !class_has_method(cl, "hashCode", 0, 0)) {
        AstMethod *m = class_add_method(cl);
        if (m) {
            m->name = lstrdup("hashCode");
            m->return_type = ast_ty_builtin(AST_TY_INT);
            m->access = AST_ACCESS_PUBLIC;
            AstStmt *decl = lstmt_new(AST_ST_DECL, line, col);
            decl->type = ast_ty_builtin(AST_TY_INT);
            decl->name = lstrdup("result");
            int sup = call_super && cl->super_name && cl->super_name[0] &&
                      strcmp(cl->super_name, "java/lang/Object") != 0 &&
                      strcmp(cl->super_name, "java.lang.Object") != 0 &&
                      strcmp(cl->super_name, "Object") != 0;
            if (sup)
                decl->expr = lcall_expr(lsuper_expr(line, col), "hashCode",
                                        NULL, 0, line, col);
            else
                decl->expr = lint_expr(1, line, col);
            block_add(&m->body, decl);
            for (int k = 0; k < cl->field_count; k++) {
                AstField *f = &cl->fields[k];
                if (f->is_static || !f->name) continue;
                AstExpr *h = hash_field_expr(f, line, col);
                AstExpr *res = lname_expr("result", line, col);
                AstExpr *m31 = lbin_expr(AST_OP_MUL, lint_expr(31, line, col),
                                         res, line, col);
                AstExpr *add = lbin_expr(AST_OP_ADD, m31, h, line, col);
                AstStmt *st = lstmt_new(AST_ST_ASSIGN, line, col);
                st->name = lstrdup("result");
                st->expr = add;
                st->type = ast_ty_builtin(AST_TY_INT);
                block_add(&m->body, st);
            }
            AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
            ret->expr = lname_expr("result", line, col);
            block_add(&m->body, ret);
        }
    }

    /* toString()：用 StringBuilder 逐段 append，避免超长字段类生成
       深嵌套的字符串拼接表达式。 */
    if (gen_tostring && !class_has_method(cl, "toString", 0, 0)) {
        AstMethod *m = class_add_method(cl);
        if (m) {
            m->name = lstrdup("toString");
            m->return_type = ast_ty_object("java/lang/String");
            m->access = AST_ACCESS_PUBLIC;
            AstStmt *decl = lstmt_new(AST_ST_DECL, line, col);
            decl->type = ast_ty_object("java/lang/StringBuilder");
            decl->name = lstrdup("sb");
            decl->expr = lnew_expr("java.lang.StringBuilder", NULL, NULL, 0,
                                   line, col);
            block_add(&m->body, decl);
            char head[256];
            snprintf(head, sizeof(head), "%s(", lbasename(cl->name));
            AstStmt *hap = lstmt_new(AST_ST_EXPR, line, col);
            hap->expr = lcall1(lname_expr("sb", line, col), "append",
                               lstr_expr(head, line, col), line, col);
            block_add(&m->body, hap);
            int first = 1;
            for (int k = 0; k < cl->field_count; k++) {
                AstField *f = &cl->fields[k];
                if (f->is_static || !f->name) continue;
                char pre[256];
                snprintf(pre, sizeof(pre), "%s%s=", first ? "" : ", ", f->name);
                first = 0;
                AstStmt *pap = lstmt_new(AST_ST_EXPR, line, col);
                pap->expr = lcall1(lname_expr("sb", line, col), "append",
                                   lstr_expr(pre, line, col), line, col);
                block_add(&m->body, pap);
                AstExpr *val = lthis_field(f->name, copy_type(f->type),
                                           line, col);
                if (!is_primitive_kind(f->type.kind)) {
                    AstTypeRef objty = ast_ty_object("java/lang/Object");
                    val = lcast_expr(val, "java.lang.Object", objty, line, col);
                }
                AstStmt *vap = lstmt_new(AST_ST_EXPR, line, col);
                vap->expr = lcall1(lname_expr("sb", line, col), "append",
                                   val, line, col);
                block_add(&m->body, vap);
            }
            AstStmt *cap = lstmt_new(AST_ST_EXPR, line, col);
            cap->expr = lcall1(lname_expr("sb", line, col), "append",
                               lstr_expr(")", line, col), line, col);
            block_add(&m->body, cap);
            AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
            ret->expr = lcall_expr(lname_expr("sb", line, col), "toString",
                                   NULL, 0, line, col);
            block_add(&m->body, ret);
        }
    }
}

/* ------------------------------------------------------------------ */
/* getter / setter / 构造器                                           */
/* ------------------------------------------------------------------ */

static void gen_getter(AstClass *cl, AstField *f, int line, int col) {
    char *name = getter_name(f);
    if (!name) return;
    if (class_has_method(cl, name, 0, 0)) { free(name); return; }
    AstMethod *m = class_add_method(cl);
    if (m) {
        m->name = name;
        m->return_type = copy_type(f->type);
        m->access = AST_ACCESS_PUBLIC;
        m->is_static = f->is_static ? 1 : 0;
        AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
        if (f->is_static)
            ret->expr = lname_expr(f->name, line, col);
        else
            ret->expr = lthis_field(f->name, copy_type(f->type), line, col);
        block_add(&m->body, ret);
    } else {
        free(name);
    }
}

static void gen_setter(AstClass *cl, AstField *f, int chain, int line, int col) {
    char *name = setter_name(f);
    if (!name) return;
    if (class_has_method(cl, name, 0, 1)) { free(name); return; }
    AstMethod *m = class_add_method(cl);
    if (!m) { free(name); return; }
    m->name = name;
    m->return_type = chain ? class_self_type(cl) : ast_ty_builtin(AST_TY_VOID);
    m->access = AST_ACCESS_PUBLIC;
    m->is_static = f->is_static ? 1 : 0;
    m->params = calloc(1, sizeof(AstParam));
    if (m->params) {
        m->param_count = 1;
        m->params[0].name = lstrdup(f->name ? f->name : "value");
        m->params[0].type = copy_type(f->type);
    }
    if (f->is_static) {
        AstStmt *st = lstmt_new(AST_ST_ASSIGN, line, col);
        st->name = lstrdup(f->name ? f->name : "");
        st->expr = lname_expr(f->name ? f->name : "", line, col);
        st->type = copy_type(f->type);
        block_add(&m->body, st);
    } else {
        AstStmt *st = lstmt_new(AST_ST_FIELD_STORE, line, col);
        st->object = lthis_expr(line, col);
        st->name = lstrdup(f->name ? f->name : "");
        st->expr = lname_expr(f->name ? f->name : "", line, col);
        block_add(&m->body, st);
    }
    if (chain && !f->is_static) {
        AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
        ret->expr = lthis_expr(line, col);
        block_add(&m->body, ret);
    }
}

static int all_fields_idx(const AstClass *cl, int required_only, int *out) {
    int n = 0;
    for (int i = 0; i < cl->field_count; i++) {
        const AstField *f = &cl->fields[i];
        if (f->is_static || !f->name) continue;
        if (required_only) {
            if (!f->is_final || f->init) continue;
        } else {
            if (f->is_final && f->init) continue;
        }
        out[n++] = i;
    }
    return n;
}

/* Lombok 会把字段上可复制的注解（Spring 的 @Lazy/@Value/@Qualifier 等）
   同步到生成的构造器参数上，Spring 依赖注入依赖这些参数注解。 */
static int lombok_anno_is_ctor_copyable(const AstAnno *a) {
    if (!a || !a->type_name || !a->type_name[0]) return 0;
    const char *simple = lbasename(a->type_name);
    return strcmp(simple, "Lazy") == 0 || strcmp(simple, "Value") == 0 ||
           strcmp(simple, "Qualifier") == 0 || strcmp(simple, "Autowired") == 0 ||
           strcmp(simple, "Resource") == 0 || strcmp(simple, "Inject") == 0 ||
           strcmp(simple, "Named") == 0;
}

static void copy_ctor_param_annos(const AstField *f, AstParam *p) {
    if (!f || !p || f->anno_count <= 0 || !f->anno_list) return;
    AstAnno **list = calloc((size_t)f->anno_count, sizeof(*list));
    if (!list) return;
    int n = 0;
    for (int i = 0; i < f->anno_count; i++) {
        AstAnno *a = f->anno_list[i];
        if (lombok_anno_is_ctor_copyable(a)) list[n++] = a;
    }
    if (n > 0) {
        p->anno_list = list;
        p->anno_count = n;
    } else {
        free(list);
    }
}

static void gen_ctor(AstClass *cl, int mode, int access,
                     int line, int col) {
    int *idx = calloc((size_t)(cl->field_count ? cl->field_count : 1), sizeof(int));
    if (!idx) return;
    int n = 0;
    if (mode != 0) n = all_fields_idx(cl, mode == 1, idx);
    if (ctor_with_fields_exists(cl, idx, n)) { free(idx); return; }
    AstMethod *m = class_add_method(cl);
    if (!m) { free(idx); return; }
    m->name = lstrdup("<init>");
    m->is_ctor = 1;
    m->return_type = ast_ty_builtin(AST_TY_VOID);
    if (cl->is_enum) access = AST_ACCESS_PRIVATE;
    m->access = access;
    int total = n + (cl->is_enum ? 2 : 0);
    if (total > 0) {
        m->params = calloc((size_t)total, sizeof(AstParam));
        if (m->params) {
            m->param_count = total;
            int off = 0;
            if (cl->is_enum) {
                m->params[0].name = lstrdup("$enumName");
                m->params[0].type = ast_ty_builtin(AST_TY_STRING);
                m->params[1].name = lstrdup("$enumOrdinal");
                m->params[1].type = ast_ty_builtin(AST_TY_INT);
                off = 2;
                AstStmt *sup = lstmt_new(AST_ST_CTOR_CALL, line, col);
                sup->is_super = 1;
                sup->args = calloc(2, sizeof(AstExpr *));
                if (sup->args) {
                    sup->args[0] = lname_expr("$enumName", line, col);
                    sup->args[1] = lname_expr("$enumOrdinal", line, col);
                    sup->arg_count = 2;
                }
                block_add(&m->body, sup);
            }
            for (int k = 0; k < n; k++) {
                AstField *f = &cl->fields[idx[k]];
                m->params[off + k].name = lstrdup(f->name);
                m->params[off + k].type = copy_type(f->type);
                copy_ctor_param_annos(f, &m->params[off + k]);
            }
        }
    }
    for (int k = 0; k < n; k++) {
        AstField *f = &cl->fields[idx[k]];
        AstStmt *st = lstmt_new(AST_ST_FIELD_STORE, line, col);
        st->object = lthis_expr(line, col);
        st->name = lstrdup(f->name);
        st->expr = lname_expr(f->name, line, col);
        block_add(&m->body, st);
    }
    free(idx);
}

/* ------------------------------------------------------------------ */
/* @Builder / @FieldNameConstants                                     */
/* ------------------------------------------------------------------ */

static int program_add_class(AstProgram *p, AstClass *c) {
    AstClass *arr = realloc(p->classes,
                            (size_t)(p->class_count + 1) * sizeof(*arr));
    if (!arr) return -1;
    p->classes = arr;
    p->classes[p->class_count++] = *c;
    return 0;
}

static int program_has_raw_class(AstProgram *p, const char *name) {
    for (int i = 0; i < p->class_count; i++) {
        if (p->classes[i].name && strcmp(p->classes[i].name, name) == 0)
            return 1;
    }
    return 0;
}

static int build_fields_class(AstClass *outer, AstClass *out,
                              int line, int col) {
    char full[512];
    snprintf(full, sizeof(full), "%s$Fields", outer->name ? outer->name : "");
    AstClass sc;
    memset(&sc, 0, sizeof(sc));
    sc.name = lstrdup(full);
    sc.src_name = outer->src_name;
    sc.outer_name = lstrdup(outer->name ? outer->name : "");
    sc.is_nested = 1;
    sc.is_static_nested = 1;
    sc.nested_public = 1;
    sc.is_final = 1;
    sc.line = line;
    sc.col = col;
    for (int i = 0; i < outer->field_count; i++) {
        AstField *of = &outer->fields[i];
        if (of->is_static || !of->name) continue;
        AstField *f = class_add_field(&sc);
        if (!f) continue;
        f->name = lstrdup(of->name);
        f->type = ast_ty_object("java.lang.String");
        f->is_static = 1;
        f->is_final = 1;
        f->access = AST_ACCESS_PUBLIC;
        f->init = lstr_expr(of->name, line, col);
    }
    *out = sc;
    return 1;
}

static int build_builder_class(AstClass *outer, AstClass *out,
                               int line, int col) {
    const char *outer_name = outer->name ? outer->name : "Outer";
    const char *simple = lbasename(outer_name);
    /* outer.name 在名称解析前是原始二进制名；嵌套类的简单名在最后一个 '$' 后。 */
    const char *last_dollar = strrchr(outer_name, '$');
    if (last_dollar) simple = last_dollar + 1;
    char bsimple[256];
    snprintf(bsimple, sizeof(bsimple), "%sBuilder", simple);
    char bfull[512];
    snprintf(bfull, sizeof(bfull), "%s$%s", outer_name, bsimple);
    /* AstTypeRef.cls 是借用指针，名称解析前不能被栈缓冲区回收。 */
    char *bfull_ref = lstrdup(bfull);

    AstClass sc;
    memset(&sc, 0, sizeof(sc));
    sc.name = lstrdup(bfull);
    sc.src_name = outer->src_name;
    sc.outer_name = lstrdup(outer_name);
    sc.type_params = outer->type_params ? lstrdup(outer->type_params) : NULL;
    sc.is_nested = 1;
    sc.is_static_nested = 1;
    sc.nested_public = 1;
    sc.line = line;
    sc.col = col;

    int *idx = calloc((size_t)(outer->field_count ? outer->field_count : 1),
                      sizeof(int));
    int n = 0;
    if (idx) n = all_fields_idx(outer, 0, idx);

    /* Builder 字段 */
    for (int k = 0; k < n; k++) {
        AstField *of = &outer->fields[idx[k]];
        AstField *bf = class_add_field(&sc);
        if (!bf) continue;
        bf->name = lstrdup(of->name);
        bf->type = copy_type(of->type);
        bf->access = AST_ACCESS_PRIVATE;
        bf->is_static = 0;
        bf->is_final = 0;
    }

    /* Builder 的 setter 风格方法 */
    AstTypeRef bself = ast_ty_object(bfull_ref);
    if (sc.type_params && sc.type_params[0])
        bself.type_args = type_params_to_args(sc.type_params);
    for (int k = 0; k < n; k++) {
        AstField *of = &outer->fields[idx[k]];
        AstMethod *m = class_add_method(&sc);
        if (!m) continue;
        m->name = lstrdup(of->name);
        m->return_type = bself;
        m->access = AST_ACCESS_PUBLIC;
        m->params = calloc(1, sizeof(AstParam));
        if (m->params) {
            m->param_count = 1;
            m->params[0].name = lstrdup(of->name);
            m->params[0].type = copy_type(of->type);
        }
        AstStmt *st = lstmt_new(AST_ST_FIELD_STORE, line, col);
        st->object = lthis_expr(line, col);
        st->name = lstrdup(of->name);
        st->expr = lname_expr(of->name, line, col);
        block_add(&m->body, st);
        AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
        ret->expr = lthis_expr(line, col);
        block_add(&m->body, ret);
    }

    /* build() */
    {
        AstMethod *m = class_add_method(&sc);
        if (m) {
            m->name = lstrdup("build");
            m->return_type = class_self_type(outer);
            m->access = AST_ACCESS_PUBLIC;
            AstExpr **args = NULL;
            if (n > 0) {
                args = calloc((size_t)n, sizeof(AstExpr *));
                for (int k = 0; k < n; k++) {
                    AstField *of = &outer->fields[idx[k]];
                    args[k] = lthis_field(of->name, of->type, line, col);
                }
            }
            AstExpr *ne = lnew_expr(outer_name,
                                    (outer->type_params && outer->type_params[0])
                                        ? type_params_to_args(outer->type_params)
                                        : NULL,
                                    args, n, line, col);
            AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
            ret->expr = ne;
            block_add(&m->body, ret);
        }
    }

    free(idx);

    /* 外围类的 static builder() */
    if (!class_has_method(outer, "builder", 0, 0)) {
        AstMethod *m = class_add_method(outer);
        if (m) {
            m->name = lstrdup("builder");
            m->is_static = 1;
            m->access = AST_ACCESS_PUBLIC;
            if (outer->type_params && outer->type_params[0])
                m->type_params = lstrdup(outer->type_params);
            AstTypeRef rt = ast_ty_object(bfull_ref);
            if (outer->type_params && outer->type_params[0])
                rt.type_args = type_params_to_args(outer->type_params);
            m->return_type = rt;
            AstExpr *ne = lnew_expr(bfull,
                                    (outer->type_params && outer->type_params[0])
                                        ? type_params_to_args(outer->type_params)
                                        : NULL,
                                    NULL, 0, line, col);
            AstStmt *ret = lstmt_new(AST_ST_RETURN, line, col);
            ret->expr = ne;
            block_add(&m->body, ret);
        }
    }
    *out = sc;
    return 1;
}

/* ------------------------------------------------------------------ */
/* 单个类的 Lombok 变换                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int has_data;
    int has_value;
    int has_getter;
    int has_setter;
    int has_tostring;
    int has_equals;
    int eq_call_super;
    int has_noargs;
    int has_reqargs;
    int has_allargs;
    int allargs_access;
    int has_builder;
    int has_fieldnames;
    int has_utility;
    int has_slf4j;
    int chain;
} LClassFlags;

static void read_class_flags(AstProgram *p, AstClass *cl, LClassFlags *fl) {
    memset(fl, 0, sizeof(*fl));
    fl->allargs_access = AST_ACCESS_PUBLIC;
    AstAnno *a;
    if ((a = find_anno(p, cl->anno_list, cl->anno_count, "Data"))) fl->has_data = 1;
    if ((a = find_anno(p, cl->anno_list, cl->anno_count, "Value"))) fl->has_value = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "Getter")) fl->has_getter = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "Setter")) fl->has_setter = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "ToString")) fl->has_tostring = 1;
    if ((a = find_anno(p, cl->anno_list, cl->anno_count, "EqualsAndHashCode"))) {
        fl->has_equals = 1;
        fl->eq_call_super = anno_bool_arg(a, "callSuper", 0);
    }
    if (find_anno(p, cl->anno_list, cl->anno_count, "NoArgsConstructor"))
        fl->has_noargs = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "RequiredArgsConstructor"))
        fl->has_reqargs = 1;
    if ((a = find_anno(p, cl->anno_list, cl->anno_count, "AllArgsConstructor"))) {
        fl->has_allargs = 1;
        fl->allargs_access = access_from_lombok(anno_enum_arg(a, "access"),
                                               AST_ACCESS_PUBLIC);
    }
    if (find_anno(p, cl->anno_list, cl->anno_count, "Builder")) fl->has_builder = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "FieldNameConstants"))
        fl->has_fieldnames = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "UtilityClass"))
        fl->has_utility = 1;
    if (find_anno(p, cl->anno_list, cl->anno_count, "Slf4j")) fl->has_slf4j = 1;
    if ((a = find_anno(p, cl->anno_list, cl->anno_count, "Accessors")))
        fl->chain = anno_bool_arg(a, "chain", 0);
}

static void transform_class(AstProgram *p, AstClass *cl) {
    int line = cl->line, col = cl->col;
    LClassFlags fl;
    read_class_flags(p, cl, &fl);

    /* 方法：记录 @SneakyThrows（在建新方法之前处理源码方法） */
    int orig_methods = cl->method_count;
    for (int i = 0; i < orig_methods; i++) {
        AstMethod *m = &cl->methods[i];
        if (find_anno(p, m->anno_list, m->anno_count, "SneakyThrows"))
            m->suppress_checked_throws = 1;
        filter_lombok_annos(p, &m->anno_list, &m->anno_count);
    }

    /* 字段：读取字段级 @Getter/@Setter，再过滤注解 */
    int field_getter[512];
    int field_setter[512];
    int fc = cl->field_count < 512 ? cl->field_count : 512;
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        int fg = find_anno(p, f->anno_list, f->anno_count, "Getter") != NULL;
        int fs = find_anno(p, f->anno_list, f->anno_count, "Setter") != NULL;
        if (i < 512) { field_getter[i] = fg; field_setter[i] = fs; } else {
            if (fg) gen_getter(cl, f, line, col);
            if (fs && !(fl.has_data && f->is_final) && !fl.has_value)
                gen_setter(cl, f, fl.chain, line, col);
        }
        filter_lombok_annos(p, &f->anno_list, &f->anno_count);
    }

    filter_lombok_annos(p, &cl->anno_list, &cl->anno_count);

    if (fl.has_utility) {
        cl->is_final = 1;
        for (int i = 0; i < cl->field_count; i++) {
            AstField *f = &cl->fields[i];
            if (!f->is_static && !f->is_enum_constant) f->is_static = 1;
        }
        for (int i = 0; i < orig_methods; i++) {
            AstMethod *m = &cl->methods[i];
            if (!m->is_ctor) m->is_static = 1;
        }
    }
    if (fl.has_value) {
        cl->is_final = 1;
        for (int i = 0; i < cl->field_count; i++) {
            AstField *f = &cl->fields[i];
            if (!f->is_static) {
                f->is_final = 1;
                f->access = AST_ACCESS_PRIVATE;
            }
        }
    }

    /* 构造器 */
    /* 构造器：mode 0=无参，1=required，2=all */
    if (fl.has_noargs && !class_has_method(cl, "<init>", 1, 0))
        gen_ctor(cl, 0, AST_ACCESS_PUBLIC, line, col);
    if (fl.has_reqargs)
        gen_ctor(cl, 1, AST_ACCESS_PUBLIC, line, col);
    if (fl.has_data && !fl.has_reqargs && !fl.has_noargs && !fl.has_allargs &&
        !class_has_any_ctor(cl))
        gen_ctor(cl, 1, AST_ACCESS_PUBLIC, line, col);
    if (fl.has_allargs)
        gen_ctor(cl, 2, fl.allargs_access, line, col);
    if (fl.has_value) {
        int *idx = calloc((size_t)(cl->field_count ? cl->field_count : 1),
                          sizeof(int));
        if (idx) {
            int n = all_fields_idx(cl, 0, idx);
            if (!ctor_with_fields_exists(cl, idx, n))
                gen_ctor(cl, 2, AST_ACCESS_PUBLIC, line, col);
            free(idx);
        }
    }
    if (fl.has_builder) {
        int *idx = calloc((size_t)(cl->field_count ? cl->field_count : 1),
                          sizeof(int));
        if (idx) {
            int n = all_fields_idx(cl, 0, idx);
            if (!ctor_with_fields_exists(cl, idx, n))
                gen_ctor(cl, 2, AST_ACCESS_PACKAGE, line, col);
            free(idx);
        }
    }

    /* 字段级 @Getter/@Setter 与类级 @Data/@Value/@Getter/@Setter */
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        if (!f->name) continue;
        int fg = (i < fc && i < 512 && field_getter[i]);
        int fs = (i < fc && i < 512 && field_setter[i]);
        int want_get, want_set;
        if (f->is_static) {
            /* 类级 @Getter/@Setter 不作用于静态字段；字段级注解才生成静态访问器 */
            want_get = fg && !fl.has_utility;
            want_set = fs && !f->is_final && !fl.has_value;
        } else {
            want_get = fl.has_getter || fl.has_data || fl.has_value || fg;
            want_set = fl.has_setter || fl.has_data || fs;
            if (fl.has_value) want_set = 0;
            if (f->is_final) want_set = 0;
        }
        if (want_get) gen_getter(cl, f, line, col);
        if (want_set) gen_setter(cl, f, fl.chain, line, col);
    }

    /* equals / hashCode / toString */
    if (fl.has_data || fl.has_value || fl.has_equals || fl.has_tostring) {
        int gen_ts = fl.has_data || fl.has_value || fl.has_tostring;
        int has_eq = fl.has_data || fl.has_value || fl.has_equals;
        if (has_eq || gen_ts)
            gen_equals_hash_tostring(cl, has_eq, gen_ts, fl.eq_call_super,
                                     line, col);
    }

    if (fl.has_slf4j) {
        int has_log_field = 0;
        for (int i = 0; i < cl->field_count; i++)
            if (cl->fields[i].name && strcmp(cl->fields[i].name, "log") == 0)
                has_log_field = 1;
        if (!has_log_field) {
            AstField *lf = class_add_field(cl);
            if (lf) {
                lf->name = lstrdup("log");
                lf->type = ast_ty_object("org.slf4j.Logger");
                lf->is_static = 1;
                lf->is_final = 1;
                lf->access = AST_ACCESS_PRIVATE;
                AstExpr *args[1] = { lclass_lit(cl->name, line, col) };
                lf->init = lstatic_call("org.slf4j.LoggerFactory", "getLogger",
                                        args, 1, line, col);
            }
        }
    }

    if (fl.has_utility && !class_has_any_ctor(cl)) {
        AstMethod *m = class_add_method(cl);
        if (m) {
            m->name = lstrdup("<init>");
            m->is_ctor = 1;
            m->return_type = ast_ty_builtin(AST_TY_VOID);
            m->access = AST_ACCESS_PRIVATE;
            AstExpr *args[1] = {
                lstr_expr("This is a utility class and cannot be instantiated",
                          line, col)
            };
            AstStmt *th = lstmt_new(AST_ST_THROW, line, col);
            th->expr = lnew_expr("java.lang.UnsupportedOperationException",
                                 NULL, args, 1, line, col);
            block_add(&m->body, th);
        }
    }

    AstClass fcls, bcls;
    int has_f = 0, has_b = 0;
    memset(&fcls, 0, sizeof(fcls));
    memset(&bcls, 0, sizeof(bcls));
    if (fl.has_fieldnames) {
        build_fields_class(cl, &fcls, line, col);
        if (!program_has_raw_class(p, fcls.name)) has_f = 1;
    }
    if (fl.has_builder) {
        build_builder_class(cl, &bcls, line, col);
        if (!program_has_raw_class(p, bcls.name)) has_b = 1;
    }
    if (has_f) program_add_class(p, &fcls);
    if (has_b) program_add_class(p, &bcls);
}

/* ------------------------------------------------------------------ */
/* 入口                                                               */
/* ------------------------------------------------------------------ */

int lombok_transform_program(AstProgram *program) {
    if (!program) return 0;
    int orig_classes = program->class_count;
    for (int i = 0; i < orig_classes; i++) {
        transform_class(program, &program->classes[i]);
    }
    /* 方法/构造器/初始化块里的 @Cleanup */
    for (int i = 0; i < program->class_count; i++) {
        AstClass *cl = &program->classes[i];
        for (int m = 0; m < cl->method_count; m++)
            cleanup_transform_block(&cl->methods[m].body);
        for (int b = 0; b < cl->static_block_count; b++)
            cleanup_transform_block(&cl->static_blocks[b].block);
        for (int b = 0; b < cl->instance_block_count; b++)
            cleanup_transform_block(&cl->instance_blocks[b].block);
    }
    return 0;
}