#include "lower.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *src_name;
    IrMethod *method;
    int *marks;
    int mark_count;
    int mark_cap;
    int failed;
    IrProgram *program;   /* 用于追加 lambda 合成方法 */
    int method_cap;
    int lambda_counter;
    int temp_counter;
    int cur_switch_slot;
} Lower;

static IrExpr *lower_expr(Lower *L, const AstExpr *e);
static IrExpr *new_ir(IrExprKind kind);
static void fail_at(Lower *L, int line, int col, const char *msg);

/* 常量表达式按 JLS 15.29 折叠：这里的 part 若是字面量就能直接算出文本 */
static int const_text(const AstExpr *e, const char **out, char *buf, size_t cap) {
    if (e->kind == AST_EX_STRING) { *out = e->u.string; return 0; }
    if (e->kind == AST_EX_INT) {
        snprintf(buf, cap, "%d", e->u.int_value);
        *out = buf;
        return 0;
    }
    if (e->kind == AST_EX_BOOL) { *out = e->u.int_value ? "true" : "false"; return 0; }
    return -1;
}

/* 把 a + b + c 摊平成同一调用点的参数序列，与 javac 的 StringConcat 一致：
   拼接满足结合律，左右展开都不改变求值顺序 */
static int collect_concat(Lower *L, const AstExpr *e, const AstExpr ***list,
                          int *count, int *cap) {
    if (e->kind == AST_EX_BIN && e->u.bin.op == AST_OP_ADD && e->ty.kind == AST_TY_STRING) {
        if (collect_concat(L, e->u.bin.lhs, list, count, cap) != 0) return -1;
        return collect_concat(L, e->u.bin.rhs, list, count, cap);
    }
    if (*count >= *cap) {
        int next = *cap ? *cap * 2 : 4;
        const AstExpr **tmp = realloc((void *)*list, (size_t)next * sizeof(**list));
        if (!tmp) {
            fail_at(L, e->line, e->col, "out of memory");
            return -1;
        }
        *list = tmp;
        *cap = next;
    }
    (*list)[(*count)++] = e;
    return 0;
}

static IrExpr *lower_concat(Lower *L, const AstExpr *e) {
    const AstExpr **list = NULL;
    int count = 0;
    int cap = 0;
    if (collect_concat(L, e, &list, &count, &cap) != 0) {
        free(list);
        return NULL;
    }

    /* 全常量的拼接在编译期就是常量，javac 直接落成 ldc "..." */
    int all_const = 1;
    for (int i = 0; i < count; i++) {
        char buf[16];
        const char *text = NULL;
        if (const_text(list[i], &text, buf, sizeof(buf)) != 0) { all_const = 0; break; }
    }
    if (all_const) {
        Buffer text;
        buf_init(&text);
        for (int i = 0; i < count; i++) {
            char buf[16];
            const char *part = NULL;
            const_text(list[i], &part, buf, sizeof(buf));
            buf_bytes(&text, (const uint8_t *)part, strlen(part));
        }
        IrExpr *n = new_ir(EX_STRING);
        if (!n) {
            buf_free(&text);
            free(list);
            fail_at(L, e->line, e->col, "out of memory");
            return NULL;
        }
        n->u.string = malloc(text.len + 1);
        if (!n->u.string) {
            buf_free(&text);
            free(list);
            fail_at(L, e->line, e->col, "out of memory");
            return NULL;
        }
        if (text.len > 0) memcpy(n->u.string, text.data, text.len);
        n->u.string[text.len] = 0;
        buf_free(&text);
        free(list);
        return n;
    }
    IrExpr *n = new_ir(EX_CONCAT);
    if (!n) {
        free(list);
        fail_at(L, e->line, e->col, "out of memory");
        return NULL;
    }
    n->u.concat.parts = calloc((size_t)count, sizeof(IrExpr *));
    if (!n->u.concat.parts) {
        free(list);
        fail_at(L, e->line, e->col, "out of memory");
        return NULL;
    }
    for (int i = 0; i < count; i++) {
        n->u.concat.parts[i] = lower_expr(L, list[i]);
        if (!n->u.concat.parts[i]) {
            free(list);
            return NULL;
        }
        n->u.concat.count++;
    }
    free(list);
    return n;
}
static int lower_stmt(Lower *L, const AstStmt *s, IrStmt *out);
static int lower_block(Lower *L, const AstBlock *in, IrBlock *out, int push_scope);

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static IrExpr *new_ir(IrExprKind kind) {
    IrExpr *e = ir_alloc_expr();
    if (!e) return NULL;
    e->kind = kind;
    return e;
}

static void fail_at(Lower *L, int line, int col, const char *msg) {
    if (L->failed) return;
    fprintf(stderr, "%s:%d:%d: error: %s\n", L->src_name, line, col, msg);
    L->failed = 1;
}

static IrType map_type(AstTypeRef t) {
    return (IrType)t.kind;
}

/* 类型 → JVM 描述符；类名来自 AstTypeRef.cls */
static const char *desc_of(AstTypeRef t, char *buf, size_t cap) {
    switch (t.kind) {
        case AST_TY_INT: return "I";
        case AST_TY_LONG: return "J";
        case AST_TY_FLOAT: return "F";
        case AST_TY_DOUBLE: return "D";
        case AST_TY_BYTE: return "B";
        case AST_TY_SHORT: return "S";
        case AST_TY_BOOL: return "Z";
        case AST_TY_CHAR: return "C";
        case AST_TY_VOID: return "V";
        case AST_TY_STRING: return "Ljava/lang/String;";
        case AST_TY_INT_ARRAY: return "[I";
        case AST_TY_BOOL_ARRAY: return "[Z";
        case AST_TY_BOOL_ARRAY2: return "[[Z";
        case AST_TY_BOOL_ARRAY3: return "[[[Z";
        case AST_TY_BYTE_ARRAY: return "[B";
        case AST_TY_CHAR_ARRAY: return "[C";
        case AST_TY_SHORT_ARRAY: return "[S";
        case AST_TY_LONG_ARRAY: return "[J";
        case AST_TY_FLOAT_ARRAY: return "[F";
        case AST_TY_DOUBLE_ARRAY: return "[D";
        case AST_TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case AST_TY_INT_ARRAY2: return "[[I";
        case AST_TY_BYTE_ARRAY2: return "[[B";
        case AST_TY_CHAR_ARRAY2: return "[[C";
        case AST_TY_SHORT_ARRAY2: return "[[S";
        case AST_TY_STRING_ARRAY2: return "[[Ljava/lang/String;";
        case AST_TY_LONG_ARRAY2: return "[[J";
        case AST_TY_FLOAT_ARRAY2: return "[[F";
        case AST_TY_DOUBLE_ARRAY2: return "[[D";
        case AST_TY_INT_ARRAY3: return "[[[I";
        case AST_TY_BYTE_ARRAY3: return "[[[B";
        case AST_TY_CHAR_ARRAY3: return "[[[C";
        case AST_TY_SHORT_ARRAY3: return "[[[S";
        case AST_TY_STRING_ARRAY3: return "[[[Ljava/lang/String;";
        case AST_TY_LONG_ARRAY3: return "[[[J";
        case AST_TY_FLOAT_ARRAY3: return "[[[F";
        case AST_TY_DOUBLE_ARRAY3: return "[[[D";
        case AST_TY_REF_ARRAY:
            if (!t.cls) return "[Ljava/lang/Object;";
            snprintf(buf, cap, "[L%s;", t.cls);
            return buf;
        case AST_TY_REF_ARRAY2:
            if (!t.cls) return "[[Ljava/lang/Object;";
            snprintf(buf, cap, "[[L%s;", t.cls);
            return buf;
        case AST_TY_REF_ARRAY3:
            if (!t.cls) return "[[[Ljava/lang/Object;";
            snprintf(buf, cap, "[[[L%s;", t.cls);
            return buf;
        case AST_TY_OBJECT:
            if (!t.cls) return "Ljava/lang/Object;";
            snprintf(buf, cap, "L%s;", t.cls);
            return buf;
        default: return "I";
    }
}

static char *dup_desc(AstTypeRef t) {
    char buf[1024];
    return dup_text(desc_of(t, buf, sizeof(buf)));
}

/* 解析 JVM 描述符中的单个类型（用于 lower 阶段合成 lambda 包装方法的签名）。 */
static AstTypeRef lower_ty_from_desc(const char **pp) {
    const char *p = pp && *pp ? *pp : NULL;
    if (!p || !*p) return ast_ty_builtin(AST_TY_VOID);
    if (*p == '[') {
        int dims = 0;
        while (*p == '[') { dims++; p++; }
        if (*p == 'L') {
            const char *semi = strchr(p, ';');
            if (!semi) { *pp = p; return ast_ty_ref_array("java/lang/Object", dims - 1); }
            size_t n = (size_t)(semi - p - 1);
            char name[256];
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, p + 1, n);
            name[n] = 0;
            *pp = semi + 1;
            if (dims == 1 && strcmp(name, "java/lang/String") == 0)
                return ast_ty_builtin(AST_TY_STRING_ARRAY);
            return ast_ty_ref_array(dup_text(name), dims - 1);
        }
        char base = *p ? *p++ : 'V';
        *pp = p;
        if (dims == 1) {
            switch (base) {
                case 'Z': return ast_ty_builtin(AST_TY_BOOL_ARRAY);
                case 'B': return ast_ty_builtin(AST_TY_BYTE_ARRAY);
                case 'C': return ast_ty_builtin(AST_TY_CHAR_ARRAY);
                case 'S': return ast_ty_builtin(AST_TY_SHORT_ARRAY);
                case 'I': return ast_ty_builtin(AST_TY_INT_ARRAY);
                case 'J': return ast_ty_builtin(AST_TY_LONG_ARRAY);
                case 'F': return ast_ty_builtin(AST_TY_FLOAT_ARRAY);
                case 'D': return ast_ty_builtin(AST_TY_DOUBLE_ARRAY);
                default: return ast_ty_ref_array("java/lang/Object", 0);
            }
        }
        return ast_ty_ref_array("java/lang/Object", dims - 1);
    }
    *pp = p + 1;
    switch (*p) {
        case 'Z': return ast_ty_builtin(AST_TY_BOOL);
        case 'B': return ast_ty_builtin(AST_TY_BYTE);
        case 'C': return ast_ty_builtin(AST_TY_CHAR);
        case 'S': return ast_ty_builtin(AST_TY_SHORT);
        case 'I': return ast_ty_builtin(AST_TY_INT);
        case 'J': return ast_ty_builtin(AST_TY_LONG);
        case 'F': return ast_ty_builtin(AST_TY_FLOAT);
        case 'D': return ast_ty_builtin(AST_TY_DOUBLE);
        case 'V': return ast_ty_builtin(AST_TY_VOID);
        case 'L': {
            const char *semi = strchr(p, ';');
            if (!semi) return ast_ty_object("java/lang/Object");
            size_t n = (size_t)(semi - p - 1);
            char name[256];
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, p + 1, n);
            name[n] = 0;
            *pp = semi + 1;
            if (strcmp(name, "java/lang/String") == 0)
                return ast_ty_builtin(AST_TY_STRING);
            return ast_ty_object(dup_text(name));
        }
        default: return ast_ty_object("java/lang/Object");
    }
}

static int lower_desc_param_types(const char *desc, AstTypeRef *params,
                                  int max, int *out_n, AstTypeRef *out_ret) {
    if (!desc || *desc != '(' || !out_n || !out_ret) return 0;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= max) return 0;
        params[n++] = lower_ty_from_desc(&p);
    }
    if (*p != ')') return 0;
    p++;
    *out_ret = lower_ty_from_desc(&p);
    *out_n = n;
    return 1;
}

/* 泛型字段擦除描述符可能是 Object，而 sema 已按继承实参把字段类型细化为
   String/具体类；读取后需要像 javac 一样补 checkcast。 */
static char *lower_field_checkcast(const AstExpr *e) {
    const char *d = e->u.field.desc;
    const char *refined = NULL;
    if (!d) return NULL;
    if (e->ty.kind == AST_TY_STRING) refined = "java/lang/String";
    else if (e->ty.kind == AST_TY_OBJECT && e->ty.cls) refined = e->ty.cls;
    if (!refined || *d != 'L') return NULL;

    const char *semi = strchr(d + 1, ';');
    if (!semi) return NULL;
    size_t len = (size_t)(semi - d - 1);
    char erased[256];
    if (len >= sizeof(erased)) return NULL;
    memcpy(erased, d + 1, len);
    erased[len] = 0;
    return strcmp(erased, refined) == 0 ? NULL : dup_text(refined);
}

static char *build_method_desc(const AstMethod *m) {
    char buf[1024];
    size_t need = 3;
    for (int i = 0; i < m->param_count; i++) {
        need += strlen(desc_of(m->params[i].type, buf, sizeof(buf)));
    }
    need += strlen(desc_of(m->return_type, buf, sizeof(buf)));
    char *out = malloc(need);
    if (!out) return NULL;
    char *q = out;
    *q++ = '(';
    for (int i = 0; i < m->param_count; i++) {
        const char *d = desc_of(m->params[i].type, buf, sizeof(buf));
        size_t n = strlen(d);
        memcpy(q, d, n);
        q += n;
    }
    *q++ = ')';
    {
        const char *d = desc_of(m->return_type, buf, sizeof(buf));
        size_t n = strlen(d);
        memcpy(q, d, n);
        q += n;
    }
    *q = 0;
    return out;
}

static IrBinOp map_bin(AstBinOp op) {
    return (IrBinOp)op;
}

static IrCmpOp map_cmp(AstCmpOp op) {
    return (IrCmpOp)op;
}

static IrLogicOp map_logic(AstLogicOp op) {
    return (IrLogicOp)op;
}

static int scope_push(Lower *L, int mark) {
    if (L->mark_count >= L->mark_cap) {
        int cap = L->mark_cap ? L->mark_cap * 2 : 16;
        int *tmp = realloc(L->marks, (size_t)cap * sizeof(*tmp));
        if (!tmp) return -1;
        L->marks = tmp;
        L->mark_cap = cap;
    }
    L->marks[L->mark_count++] = mark;
    return 0;
}

static void scope_pop(Lower *L) {
    if (L->mark_count <= 0) return;
    L->method->locals.count = L->marks[--L->mark_count];
}

/* 独立 lowering lambda 时会临时清空 mark 栈；共享的 L->marks 数组内容
   会被 lambda 内层作用域覆盖，返回外层前必须把外层 mark 恢复回去，
   否则后续 scope_pop 会把外层 locals.count 回退到错误位置。 */
static void lower_marks_restore(Lower *L, int saved_count, const int *copy) {
    if (saved_count > 0 && copy && L->marks)
        memcpy(L->marks, copy, (size_t)saved_count * sizeof(int));
    L->mark_count = saved_count;
}

/* 反向扫描：内层作用域的同名变量优先，实现遮蔽语义 */
static int locals_find(IrLocals *l, const char *name) {
    for (int i = l->count - 1; i >= 0; i--) {
        if (l->names[i] && strcmp(l->names[i], name) == 0) return l->base + i;
    }
    return -1;
}

static IrExpr *this_local_expr(Lower *L, int line, int col) {
    IrExpr *n = new_ir(EX_LOCAL);
    if (!n) { fail_at(L, line, col, "out of memory"); return NULL; }
    /* lambda 合成方法是 static 的，捕获的 this 只是按捕获顺序排列的普通参数，
       不一定在 slot 0；必须按名字取真实槽位。 */
    int slot = locals_find(&L->method->locals, "this");
    n->u.slot = slot >= 0 ? slot : L->method->locals.base;
    n->local_type = TY_OBJECT;
    return n;
}

static int locals_ensure(Lower *L, int need, int line, int col) {
    IrLocals *l = &L->method->locals;
    if (l->count + need <= l->cap) return 0;
    int cap = l->cap ? l->cap * 2 : 8;
    while (cap < l->count + need) cap *= 2;
    char **names = realloc(l->names, (size_t)cap * sizeof(*names));
    if (!names) { fail_at(L, line, col, "out of memory"); return -1; }
    l->names = names;
    IrType *types = realloc(l->types, (size_t)cap * sizeof(*types));
    if (!types) { fail_at(L, line, col, "out of memory"); return -1; }
    l->types = types;
    char **type_cls = realloc(l->type_cls, (size_t)cap * sizeof(*type_cls));
    if (!type_cls) { fail_at(L, line, col, "out of memory"); return -1; }
    l->type_cls = type_cls;
    for (int i = l->cap; i < cap; i++) {
        l->names[i] = NULL;
        l->type_cls[i] = NULL;
    }
    l->cap = cap;
    return 0;
}

static char *dup_type_cls(AstTypeRef t) {
    if (t.kind == AST_TY_OBJECT || t.kind == AST_TY_REF_ARRAY ||
        t.kind == AST_TY_REF_ARRAY2 || t.kind == AST_TY_REF_ARRAY3) {
        return t.cls ? dup_text(t.cls) : NULL;
    }
    return NULL;
}

static int locals_add_cls(Lower *L, const char *name, IrType type, const char *cls,
                          int line, int col) {
    IrLocals *l = &L->method->locals;
    /* 同作用域重定义已由 sema 拒绝；此处只分配 slot。long 再占一格 TOP。 */
    int width = ir_type_slots(type);
    if (locals_ensure(L, width, line, col) != 0) return -1;
    if (!l->type_cls) {
        l->type_cls = calloc((size_t)l->cap, sizeof(*l->type_cls));
        if (!l->type_cls) { fail_at(L, line, col, "out of memory"); return -1; }
    }
    free(l->names[l->count]);
    free(l->type_cls[l->count]);
    l->names[l->count] = dup_text(name);
    if (!l->names[l->count]) { fail_at(L, line, col, "out of memory"); return -1; }
    l->types[l->count] = type;
    l->type_cls[l->count] = cls ? dup_text(cls) : NULL;
    int slot = l->base + l->count;
    l->count++;
    if (width == 2) {
        l->names[l->count] = NULL;
        l->types[l->count] = TY_VOID; /* 类别 2 的第二槽：StackMap 记为 TOP */
        l->type_cls[l->count] = NULL;
        l->count++;
    }
    if (l->count > l->max_count) l->max_count = l->count;
    return slot;
}

static int locals_add(Lower *L, const char *name, IrType type, int line, int col) {
    return locals_add_cls(L, name, type, NULL, line, col);
}

static int block_append(IrBlock *b, const IrStmt *s) {
    IrStmt *tmp = realloc(b->items, (size_t)(b->count + 1) * sizeof(IrStmt));
    if (!tmp) return -1;
    b->items = tmp;
    b->items[b->count++] = *s;
    return 0;
}

/* 由若干源码类型拼一个方法描述符：(captures... + params...)ret */
static char *desc_from_types(AstTypeRef *types, int count, AstTypeRef ret) {
    char buf[1024];
    size_t at = 0;
    buf[at++] = '(';
    for (int i = 0; i < count; i++) {
        char one[1024];
        const char *d = desc_of(types[i], one, sizeof(one));
        size_t n = strlen(d);
        if (at + n + 8 >= sizeof(buf)) return NULL;
        memcpy(buf + at, d, n);
        at += n;
    }
    buf[at++] = ')';
    char one[1024];
    const char *d = desc_of(ret, one, sizeof(one));
    size_t n = strlen(d);
    if (at + n + 1 >= sizeof(buf)) return NULL;
    memcpy(buf + at, d, n);
    at += n;
    buf[at] = 0;
    return dup_text(buf);
}

/* 为 lambda 体生成同类的 private static 合成方法：
   参数依次是捕获值 + 函数式接口形参；返回类型即 SAM 返回类型。 */
static IrMethod *lower_lambda_method(Lower *L, const AstExpr *lam) {
    if (!L->program || L->program->method_count >= L->method_cap) {
        fail_at(L, lam->line, lam->col, "too many lambda expressions in one class");
        return NULL;
    }
    char namebuf[64];
    snprintf(namebuf, sizeof(namebuf), "lambda$%d", L->lambda_counter++);
    IrMethod *m = &L->program->methods[L->program->method_count++];
    memset(m, 0, sizeof(*m));
    m->name = dup_text(namebuf);
    m->line = lam->line;
    m->col = lam->col;
    m->return_type = map_type(lam->u.lambda.ret_type);
    m->is_static = 1;
    m->access = (L->program && L->program->is_interface) ? IR_ACCESS_PUBLIC
                                                         : IR_ACCESS_PRIVATE;
    if (!m->name) {
        fail_at(L, lam->line, lam->col, "out of memory");
        return NULL;
    }

    int cap_n = lam->u.lambda.cap_count;
    int par_n = lam->u.lambda.param_count;
    int total = cap_n + par_n;
    AstTypeRef *all_types = NULL;
    if (total > 0) {
        all_types = calloc((size_t)total, sizeof(*all_types));
        if (!all_types) {
            fail_at(L, lam->line, lam->col, "out of memory");
            return NULL;
        }
    }
    for (int i = 0; i < cap_n; i++) all_types[i] = lam->u.lambda.cap_types[i];
    for (int i = 0; i < par_n; i++) all_types[cap_n + i] = lam->u.lambda.param_types[i];
    m->desc = desc_from_types(all_types, total, lam->u.lambda.ret_type);
    free(all_types);
    if (!m->desc) {
        fail_at(L, lam->line, lam->col, "lambda descriptor too long");
        return NULL;
    }

    if (total > 0) {
        m->params = calloc((size_t)total, sizeof(IrParam));
        if (!m->params) {
            fail_at(L, lam->line, lam->col, "out of memory");
            return NULL;
        }
    }
    for (int i = 0; i < cap_n; i++) {
        m->params[m->param_count].name = dup_text(lam->u.lambda.cap_names[i]);
        m->params[m->param_count].type = map_type(lam->u.lambda.cap_types[i]);
        m->params[m->param_count].type_cls = dup_type_cls(lam->u.lambda.cap_types[i]);
        if (!m->params[m->param_count].name) {
            fail_at(L, lam->line, lam->col, "out of memory");
            return NULL;
        }
        m->param_count++;
    }
    for (int i = 0; i < par_n; i++) {
        m->params[m->param_count].name = dup_text(lam->u.lambda.param_names[i]);
        m->params[m->param_count].type = map_type(lam->u.lambda.param_types[i]);
        m->params[m->param_count].type_cls = dup_type_cls(lam->u.lambda.param_types[i]);
        if (!m->params[m->param_count].name) {
            fail_at(L, lam->line, lam->col, "out of memory");
            return NULL;
        }
        m->param_count++;
    }

    /* 建局部变量表：base=0；参数槽由 locals_add_cls 顺序分配 */
    int slots = 0;
    for (int i = 0; i < m->param_count; i++) slots += ir_type_slots(m->params[i].type);
    m->locals.base = 0;
    m->locals.count = 0;
    m->locals.max_count = 0;
    m->locals.cap = slots > 0 ? slots : 1;
    m->locals.names = calloc((size_t)m->locals.cap, sizeof(char *));
    m->locals.types = calloc((size_t)m->locals.cap, sizeof(IrType));
    m->locals.type_cls = calloc((size_t)m->locals.cap, sizeof(char *));
    if (!m->locals.names || !m->locals.types || !m->locals.type_cls) {
        fail_at(L, lam->line, lam->col, "out of memory");
        return NULL;
    }

    IrMethod *saved_method = L->method;
    int saved_marks = L->mark_count;
    int *saved_marks_copy = NULL;
    if (saved_marks > 0) {
        saved_marks_copy = malloc((size_t)saved_marks * sizeof(int));
        if (!saved_marks_copy) {
            fail_at(L, lam->line, lam->col, "out of memory");
            return NULL;
        }
        memcpy(saved_marks_copy, L->marks, (size_t)saved_marks * sizeof(int));
    }
    L->method = m;
    L->mark_count = 0;
    for (int i = 0; i < m->param_count; i++) {
        if (locals_add_cls(L, m->params[i].name, m->params[i].type,
                           m->params[i].type_cls, lam->line, lam->col) < 0) {
            L->method = saved_method;
            lower_marks_restore(L, saved_marks, saved_marks_copy);
            free(saved_marks_copy);
            return NULL;
        }
    }

    /* 与普通方法一致：在 lambda 体局部槽分配前预留返回值暂存槽 */
    int sc = locals_add_cls(L, "$retTmp", TY_LONG, NULL, lam->line, lam->col);
    if (sc < 0) {
        L->method = saved_method;
        lower_marks_restore(L, saved_marks, saved_marks_copy);
        free(saved_marks_copy);
        return NULL;
    }
    m->scratch_slot = sc;

    AstBlock body;
    body.items = lam->u.lambda.body_items;
    body.count = lam->u.lambda.body_count;
    IrBlock lowered = {0};
    if (lower_block(L, &body, &lowered, 1) != 0) {
        free(lowered.items);
        L->method = saved_method;
        lower_marks_restore(L, saved_marks, saved_marks_copy);
        free(saved_marks_copy);
        return NULL;
    }
    m->stmts = lowered.items;
    m->stmt_count = lowered.count;
    L->method = saved_method;
    lower_marks_restore(L, saved_marks, saved_marks_copy);
    free(saved_marks_copy);
    return m;
}

/* 捕获值在「lambda 出现的位置」求值，必须用当前方法的局部变量表。 */
static int collect_lambda_captures(Lower *L, const AstExpr *lam, IrExpr ***out,
                                   int *count) {
    *out = NULL;
    *count = 0;
    int n = lam->u.lambda.cap_count;
    if (n <= 0) return 0;
    IrExpr **caps = calloc((size_t)n, sizeof(*caps));
    if (!caps) {
        fail_at(L, lam->line, lam->col, "out of memory");
        return -1;
    }
    for (int i = 0; i < n; i++) {
        const char *name = lam->u.lambda.cap_names[i];
        int slot = locals_find(&L->method->locals, name);
        if (slot < 0 && strcmp(name, "this") == 0) {
            slot = L->method->locals.base;
        }
        if (slot < 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "internal error: unresolved capture '%s'", name);
            fail_at(L, lam->line, lam->col, msg);
            free(caps);
            return -1;
        }
        IrExpr *c = new_ir(EX_LOCAL);
        if (!c) {
            fail_at(L, lam->line, lam->col, "out of memory");
            free(caps);
            return -1;
        }
        c->u.slot = slot;
        int idx = slot - L->method->locals.base;
        c->local_type = (idx >= 0 && idx < L->method->locals.count)
                            ? L->method->locals.types[idx]
                            : map_type(lam->u.lambda.cap_types[i]);
        caps[i] = c;
    }
    *out = caps;
    *count = n;
    return 0;
}

static IrExpr *lower_array_init_expr(Lower *L, const AstExpr *e, AstTypeRef arr_ty) {
    int rank = 0;
    AstTypeRef cur = arr_ty;
    while (ast_ty_is_array(cur)) {
        rank++;
        cur = ast_ty_element(cur);
        if (rank > 3) {
            fail_at(L, e->line, e->col, "array initializer deeper than 3 dimensions");
            return NULL;
        }
    }
    if (rank == 0) {
        fail_at(L, e->line, e->col, "array initializer requires array type");
        return NULL;
    }
    IrExpr *n = new_ir(EX_ARRAY_INIT);
    if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
    n->u.array_init.elem_type = map_type(cur);
    n->u.array_init.elem_cls = NULL;
    if (cur.kind == AST_TY_STRING) {
        n->u.array_init.elem_cls = dup_text("java/lang/String");
    } else if (cur.kind == AST_TY_OBJECT && cur.cls) {
        n->u.array_init.elem_cls = dup_text(cur.cls);
    }
    if ((cur.kind == AST_TY_STRING || cur.kind == AST_TY_OBJECT) &&
        !n->u.array_init.elem_cls) {
        fail_at(L, e->line, e->col, "out of memory");
        return NULL;
    }
    n->u.array_init.rank = rank;
    n->u.array_init.count = e->u.array_init.count;
    if (e->u.array_init.count > 0) {
        n->u.array_init.items =
            calloc((size_t)e->u.array_init.count, sizeof(IrExpr *));
        if (!n->u.array_init.items) {
            fail_at(L, e->line, e->col, "out of memory");
            return NULL;
        }
        AstTypeRef inner_ty = ast_ty_element(arr_ty);
        for (int i = 0; i < e->u.array_init.count; i++) {
            const AstExpr *item = e->u.array_init.items[i];
            IrExpr *li = (item && item->kind == AST_EX_ARRAY_INIT)
                             ? lower_array_init_expr(L, item, inner_ty)
                             : lower_expr(L, item);
            if (!li) return NULL;
            n->u.array_init.items[i] = li;
        }
    }
    return n;
}

static IrExpr *lower_expr(Lower *L, const AstExpr *e) {
    if (!e || L->failed) return NULL;
    switch (e->kind) {
        case AST_EX_INT:
        case AST_EX_CHAR: {
            IrExpr *n = new_ir(EX_INT);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.int_value = e->u.int_value;
            return n;
        }
        case AST_EX_LONG: {
            IrExpr *n = new_ir(EX_LONG);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.long_value = e->u.long_value;
            return n;
        }
        case AST_EX_FLOAT: {
            IrExpr *n = new_ir(EX_FLOAT);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.float_value = e->u.float_value;
            return n;
        }
        case AST_EX_DOUBLE: {
            IrExpr *n = new_ir(EX_DOUBLE);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.double_value = e->u.double_value;
            return n;
        }
        case AST_EX_BOOL: {
            IrExpr *n = new_ir(EX_BOOL);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.int_value = e->u.int_value;
            return n;
        }
        case AST_EX_STRING: {
            IrExpr *n = new_ir(EX_STRING);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.string = dup_text(e->u.string);
            if (!n->u.string) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            return n;
        }
        case AST_EX_NAME: {
            /* 名字合法性由 sema resolve 保证 */
            if (e->u.name.is_field == 2) {
                IrExpr *obj = this_local_expr(L, e->line, e->col);
                if (!obj) return NULL;
                IrExpr *n = new_ir(EX_FIELD);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.field.object = obj;
                n->u.field.name = dup_text(e->u.name.name);
                n->u.field.type = map_type(e->ty);
                n->u.field.desc = dup_desc(e->ty);
                if (!n->u.field.name) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                return n;
            }
            if (e->u.name.is_field == 1) {
                IrExpr *n = new_ir(EX_STATIC);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.field.object = NULL;
                n->u.field.owner = e->u.name.owner ? dup_text(e->u.name.owner)
                                                   : NULL;
                n->u.field.name = dup_text(e->u.name.name);
                n->u.field.type = map_type(e->ty);
                n->u.field.desc = dup_desc(e->ty);
                if (!n->u.field.name) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                return n;
            }
            int slot = locals_find(&L->method->locals, e->u.name.name);
            if (slot < 0) {
                fail_at(L, e->line, e->col, "internal error: unresolved name");
                return NULL;
            }
            IrExpr *n = new_ir(EX_LOCAL);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.slot = slot;
            int idx = slot - L->method->locals.base;
            n->local_type = (idx >= 0 && idx < L->method->locals.count)
                                ? L->method->locals.types[idx]
                                : map_type(e->ty);
            return n;
        }
        case AST_EX_LAMBDA: {
            IrExpr **caps = NULL;
            int cap_n = 0;
            if (collect_lambda_captures(L, e, &caps, &cap_n) != 0) return NULL;
            IrMethod *m = lower_lambda_method(L, e);
            if (!m) {
                free(caps);
                return NULL;
            }
            IrExpr *n = new_ir(EX_LAMBDA);
            if (!n) {
                fail_at(L, e->line, e->col, "out of memory");
                free(caps);
                return NULL;
            }
            n->u.lambda.iface = e->u.lambda.iface.cls
                                    ? dup_text(e->u.lambda.iface.cls) : NULL;
            n->u.lambda.sam_name = e->u.lambda.sam_name
                                       ? dup_text(e->u.lambda.sam_name) : NULL;
            n->u.lambda.sam_desc = e->u.lambda.sam_desc
                                       ? dup_text(e->u.lambda.sam_desc) : NULL;
            n->u.lambda.inst_desc = e->u.lambda.inst_desc
                                        ? dup_text(e->u.lambda.inst_desc) : NULL;
            n->u.lambda.impl_owner = dup_text(L->program->class_name);
            n->u.lambda.impl_name = dup_text(m->name);
            n->u.lambda.impl_desc = dup_text(m->desc);
            n->u.lambda.ref_kind = 6; /* REF_invokeStatic */
            n->u.lambda.impl_owner_iface = e->u.lambda.impl_owner_iface;
            n->u.lambda.captures = caps;
            n->u.lambda.capture_count = cap_n;
            if (cap_n > 0) {
                n->u.lambda.cap_descs = calloc((size_t)cap_n, sizeof(char *));
                if (!n->u.lambda.cap_descs) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                for (int i = 0; i < cap_n; i++) {
                    char dbuf[512];
                    n->u.lambda.cap_descs[i] =
                        dup_text(desc_of(e->u.lambda.cap_types[i], dbuf, sizeof(dbuf)));
                    if (!n->u.lambda.cap_descs[i]) {
                        fail_at(L, e->line, e->col, "out of memory");
                        return NULL;
                    }
                }
            }
            if (!n->u.lambda.iface || !n->u.lambda.sam_name ||
                !n->u.lambda.sam_desc || !n->u.lambda.inst_desc ||
                !n->u.lambda.impl_owner ||
                !n->u.lambda.impl_name || !n->u.lambda.impl_desc) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            return n;
        }
        case AST_EX_METHOD_REF: {
            /* 数组构造器引用 T[]::new：脱糖成 (n) -> new T[n] 的合成 lambda */
            if (e->u.method_ref.is_ctor && e->u.method_ref.impl_owner &&
                e->u.method_ref.impl_owner[0] == '[') {
                AstStmt st;
                AstExpr ret_val, new_arr, size_name, lam;
                memset(&st, 0, sizeof(st));
                memset(&ret_val, 0, sizeof(ret_val));
                memset(&new_arr, 0, sizeof(new_arr));
                memset(&size_name, 0, sizeof(size_name));
                memset(&lam, 0, sizeof(lam));
                AstTypeRef arr_ty = e->u.method_ref.impl_ret;
                char *pname = "$arrlen";
                AstTypeRef ptypes[1] = { ast_ty_builtin(AST_TY_INT) };
                size_name.kind = AST_EX_NAME;
                size_name.line = e->line;
                size_name.col = e->col;
                size_name.ty = ast_ty_builtin(AST_TY_INT);
                size_name.u.name.name = pname;
                new_arr.kind = AST_EX_NEW_ARRAY;
                new_arr.line = e->line;
                new_arr.col = e->col;
                new_arr.ty = arr_ty;
                new_arr.u.new_array.elem_type = ast_ty_element(arr_ty);
                new_arr.u.new_array.size = &size_name;
                new_arr.u.new_array.dims = 1;
                st.kind = AST_ST_RETURN;
                st.line = e->line;
                st.col = e->col;
                st.expr = &new_arr;
                lam.kind = AST_EX_LAMBDA;
                lam.line = e->line;
                lam.col = e->col;
                lam.ty = e->ty;
                lam.u.lambda.param_names = &pname;
                lam.u.lambda.param_types = ptypes;
                lam.u.lambda.param_count = 1;
                lam.u.lambda.body_items = &st;
                lam.u.lambda.body_count = 1;
                lam.u.lambda.iface = e->u.method_ref.iface;
                lam.u.lambda.sam_name = e->u.method_ref.sam_name;
                lam.u.lambda.sam_desc = e->u.method_ref.sam_desc;
                lam.u.lambda.inst_desc = e->u.method_ref.inst_desc;
                lam.u.lambda.ret_type = arr_ty;
                IrMethod *m = lower_lambda_method(L, &lam);
                if (!m) return NULL;
                IrExpr *n = new_ir(EX_LAMBDA);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.lambda.iface = lam.u.lambda.iface.cls
                                        ? dup_text(lam.u.lambda.iface.cls) : NULL;
                n->u.lambda.sam_name = lam.u.lambda.sam_name
                                           ? dup_text(lam.u.lambda.sam_name) : NULL;
                n->u.lambda.sam_desc = lam.u.lambda.sam_desc
                                           ? dup_text(lam.u.lambda.sam_desc) : NULL;
                n->u.lambda.inst_desc = lam.u.lambda.inst_desc
                                            ? dup_text(lam.u.lambda.inst_desc) : NULL;
                n->u.lambda.impl_owner = dup_text(L->program->class_name);
                n->u.lambda.impl_name = dup_text(m->name);
                n->u.lambda.impl_desc = dup_text(m->desc);
                n->u.lambda.ref_kind = 6;
                n->u.lambda.impl_owner_iface =
                    (L->program && L->program->is_interface) ? 1 : 0;
                if (!n->u.lambda.iface || !n->u.lambda.sam_name ||
                    !n->u.lambda.sam_desc || !n->u.lambda.inst_desc ||
                    !n->u.lambda.impl_owner || !n->u.lambda.impl_name ||
                    !n->u.lambda.impl_desc) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                return n;
            }
            /* 实例方法引用指向 varargs 方法且省略可变参数时（如
               MergedAnnotation::asAnnotationAttributes 或 registry::getObject），
               JVM 方法句柄需要显式传入空数组；LambdaMetafactory 不会自动做
               varargs 适配，因此合成为一个显式构造空数组的 lambda 方法。 */
            int is_unbound_ref = e->u.method_ref.is_type &&
                                 !e->u.method_ref.receiver;
            int is_iface_super_ref = e->u.method_ref.receiver &&
                                     e->u.method_ref.receiver->kind == AST_EX_IFACE_SUPER;
            int is_bound_ref = e->u.method_ref.receiver &&
                               (e->u.method_ref.receiver->kind == AST_EX_NAME ||
                                is_iface_super_ref);
            if (!e->u.method_ref.is_ctor &&
                (is_unbound_ref || is_bound_ref) &&
                (e->u.method_ref.ref_kind == 5 || e->u.method_ref.ref_kind == 9 ||
                 e->u.method_ref.ref_kind == 7) &&
                e->u.method_ref.impl_desc && e->u.method_ref.inst_desc &&
                e->u.method_ref.impl_owner && e->u.method_ref.impl_name) {
                AstTypeRef impl_pts[32], impl_ret;
                AstTypeRef inst_pts[32], inst_ret;
                int impl_n = 0, inst_n = 0;
                if (lower_desc_param_types(e->u.method_ref.impl_desc, impl_pts, 32,
                                           &impl_n, &impl_ret) &&
                    lower_desc_param_types(e->u.method_ref.inst_desc, inst_pts, 32,
                                           &inst_n, &inst_ret)) {
                    int need_varargs = impl_n >= 1 &&
                                       ast_ty_is_array(impl_pts[impl_n - 1]) &&
                                       ((is_unbound_ref && inst_n == impl_n) ||
                                        (is_bound_ref && inst_n + 1 == impl_n));
                    if (need_varargs || is_iface_super_ref) {
                        IrExpr *cap_expr = NULL;
                        char *cap_name = NULL;
                        AstTypeRef cap_type = ast_ty_builtin(AST_TY_VOID);
                        if (is_iface_super_ref) {
                            /* I.super::m 作为绑定引用时，javac 也会合成本类
                               lambda 方法，以 this 捕获后 invokespecial 调接口默认实现。 */
                            cap_name = dup_text("this");
                            cap_type = ast_ty_object(dup_text(L->program->class_name));
                            cap_expr = lower_expr(L, e->u.method_ref.receiver);
                            if (!cap_expr) return NULL;
                        } else if (is_bound_ref) {
                            AstExpr *receiver = e->u.method_ref.receiver;
                            cap_name = receiver->u.name.name;
                            cap_type = receiver->ty;
                            cap_expr = lower_expr(L, receiver);
                            if (!cap_expr) return NULL;
                        }
                    AstExpr lam;
                    memset(&lam, 0, sizeof(lam));
                    char *pnames[32];
                    memset(pnames, 0, sizeof(pnames));
                    for (int i = 0; i < inst_n; i++) {
                        char nb[32];
                        snprintf(nb, sizeof(nb), "$vr%d", i);
                        pnames[i] = dup_text(nb);
                    }
                    AstExpr recv_val, arg_vals[32], zero_val, arr_val, call_val;
                    memset(&recv_val, 0, sizeof(recv_val));
                    memset(arg_vals, 0, sizeof(arg_vals));
                    memset(&zero_val, 0, sizeof(zero_val));
                    memset(&arr_val, 0, sizeof(arr_val));
                    memset(&call_val, 0, sizeof(call_val));
                    recv_val.kind = AST_EX_NAME;
                    recv_val.line = e->line; recv_val.col = e->col;
                    int arg_start = 0;
                    if (is_unbound_ref) {
                        recv_val.ty = inst_pts[0];
                        recv_val.u.name.name = pnames[0];
                        arg_start = 1;
                    } else {
                        recv_val.ty = cap_type;
                        recv_val.u.name.name = cap_name;
                        arg_start = 0;
                    }
                    AstExpr *call_args[32];
                    int ai = 0;
                    for (int i = arg_start; i < inst_n && ai < 31; i++, ai++) {
                        arg_vals[ai].kind = AST_EX_NAME;
                        arg_vals[ai].line = e->line;
                        arg_vals[ai].col = e->col;
                        arg_vals[ai].ty = inst_pts[i];
                        arg_vals[ai].u.name.name = pnames[i];
                        call_args[ai] = &arg_vals[ai];
                    }
                    if (need_varargs) {
                        zero_val.kind = AST_EX_INT;
                        zero_val.line = e->line; zero_val.col = e->col;
                        zero_val.ty = ast_ty_builtin(AST_TY_INT);
                        zero_val.u.int_value = 0;
                        AstTypeRef arr_ty = impl_pts[impl_n - 1];
                        arr_val.kind = AST_EX_NEW_ARRAY;
                        arr_val.line = e->line; arr_val.col = e->col;
                        arr_val.ty = arr_ty;
                        arr_val.u.new_array.elem_type = ast_ty_element(arr_ty);
                        arr_val.u.new_array.size = &zero_val;
                        arr_val.u.new_array.dims = 1;
                        call_args[ai++] = &arr_val;
                    }

                    call_val.kind = AST_EX_CALL;
                    call_val.line = e->line; call_val.col = e->col;
                    call_val.ty = impl_ret;
                    call_val.u.call.receiver = &recv_val;
                    call_val.u.call.owner = dup_text(
                        is_iface_super_ref && e->u.method_ref.receiver->u.iface_super
                            ? e->u.method_ref.receiver->u.iface_super
                            : e->u.method_ref.impl_owner);
                    call_val.u.call.decl_owner = dup_text(
                        is_iface_super_ref && e->u.method_ref.receiver->u.iface_super
                            ? e->u.method_ref.receiver->u.iface_super
                            : e->u.method_ref.impl_owner);
                    call_val.u.call.name = dup_text(e->u.method_ref.impl_name);
                    call_val.u.call.desc = dup_text(e->u.method_ref.impl_desc);
                    call_val.u.call.invoke_kind =
                        (e->u.method_ref.ref_kind == 7 || is_iface_super_ref)
                            ? AST_CALL_SPECIAL
                            : ((e->u.method_ref.ref_kind == 9) ? AST_CALL_INTERFACE
                                                               : AST_CALL_VIRTUAL);
                    call_val.u.call.owner_iface = e->u.method_ref.impl_owner_iface;
                    call_val.u.call.varargs_pack_from = -1;
                    call_val.u.call.arg_count = ai;
                    call_val.u.call.args = call_args;

                    AstStmt rst;
                    memset(&rst, 0, sizeof(rst));
                    rst.kind = (inst_ret.kind == AST_TY_VOID) ? AST_ST_EXPR
                                                             : AST_ST_RETURN;
                    rst.line = e->line; rst.col = e->col;
                    rst.expr = &call_val;

                    char *cap_names_local[1] = { cap_name };
                    AstTypeRef cap_types_local[1] = { cap_type };
                    lam.kind = AST_EX_LAMBDA;
                    lam.line = e->line; lam.col = e->col;
                    lam.ty = e->ty;
                    lam.u.lambda.param_names = pnames;
                    lam.u.lambda.param_types = inst_pts;
                    lam.u.lambda.param_count = inst_n;
                    if (is_bound_ref) {
                        lam.u.lambda.cap_names = cap_names_local;
                        lam.u.lambda.cap_types = cap_types_local;
                        lam.u.lambda.cap_count = 1;
                    }
                    lam.u.lambda.body_items = &rst;
                    lam.u.lambda.body_count = 1;
                    lam.u.lambda.iface = e->u.method_ref.iface;
                    lam.u.lambda.sam_name = e->u.method_ref.sam_name;
                    lam.u.lambda.sam_desc = e->u.method_ref.sam_desc;
                    lam.u.lambda.inst_desc = e->u.method_ref.inst_desc;
                    lam.u.lambda.ret_type = impl_ret;
                    IrMethod *wm = lower_lambda_method(L, &lam);
                    if (!wm) return NULL;
                    IrExpr *wn = new_ir(EX_LAMBDA);
                    if (!wn) {
                        fail_at(L, e->line, e->col, "out of memory");
                        return NULL;
                    }
                    wn->u.lambda.iface = lam.u.lambda.iface.cls
                                             ? dup_text(lam.u.lambda.iface.cls) : NULL;
                    wn->u.lambda.sam_name = lam.u.lambda.sam_name
                                                ? dup_text(lam.u.lambda.sam_name) : NULL;
                    wn->u.lambda.sam_desc = lam.u.lambda.sam_desc
                                                ? dup_text(lam.u.lambda.sam_desc) : NULL;
                    wn->u.lambda.inst_desc = lam.u.lambda.inst_desc
                                                 ? dup_text(lam.u.lambda.inst_desc) : NULL;
                    wn->u.lambda.impl_owner = dup_text(L->program->class_name);
                    wn->u.lambda.impl_name = dup_text(wm->name);
                    wn->u.lambda.impl_desc = dup_text(wm->desc);
                    wn->u.lambda.ref_kind = 6;
                    wn->u.lambda.impl_owner_iface =
                        (L->program && L->program->is_interface) ? 1 : 0;
                    if (cap_expr) {
                        wn->u.lambda.captures = calloc(1, sizeof(IrExpr *));
                        wn->u.lambda.cap_descs = calloc(1, sizeof(char *));
                        if (!wn->u.lambda.captures || !wn->u.lambda.cap_descs) {
                            fail_at(L, e->line, e->col, "out of memory");
                            return NULL;
                        }
                        wn->u.lambda.captures[0] = cap_expr;
                        wn->u.lambda.capture_count = 1;
                        wn->u.lambda.cap_descs[0] = dup_desc(cap_type);
                    }
                    if (!wn->u.lambda.iface || !wn->u.lambda.sam_name ||
                        !wn->u.lambda.sam_desc || !wn->u.lambda.inst_desc ||
                        !wn->u.lambda.impl_owner || !wn->u.lambda.impl_name ||
                        !wn->u.lambda.impl_desc) {
                        fail_at(L, e->line, e->col, "out of memory");
                        return NULL;
                    }
                    return wn;
                    }
                }
            }
            IrExpr *recv = NULL;
            if (e->u.method_ref.receiver) {
                recv = lower_expr(L, e->u.method_ref.receiver);
                if (!recv) return NULL;
            }
            IrExpr *n = new_ir(EX_LAMBDA);
            if (!n) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            n->u.lambda.iface = e->u.method_ref.iface.cls
                                    ? dup_text(e->u.method_ref.iface.cls) : NULL;
            n->u.lambda.sam_name = e->u.method_ref.sam_name
                                       ? dup_text(e->u.method_ref.sam_name) : NULL;
            n->u.lambda.sam_desc = e->u.method_ref.sam_desc
                                       ? dup_text(e->u.method_ref.sam_desc) : NULL;
            n->u.lambda.inst_desc = e->u.method_ref.inst_desc
                                        ? dup_text(e->u.method_ref.inst_desc) : NULL;
            n->u.lambda.impl_owner = e->u.method_ref.impl_owner
                                         ? dup_text(e->u.method_ref.impl_owner) : NULL;
            n->u.lambda.impl_name = e->u.method_ref.impl_name
                                        ? dup_text(e->u.method_ref.impl_name) : NULL;
            n->u.lambda.impl_desc = e->u.method_ref.impl_desc
                                        ? dup_text(e->u.method_ref.impl_desc) : NULL;
            n->u.lambda.ref_kind = e->u.method_ref.ref_kind;
            n->u.lambda.impl_owner_iface = e->u.method_ref.impl_owner_iface;
            if (recv) {
                n->u.lambda.captures = calloc(1, sizeof(IrExpr *));
                if (!n->u.lambda.captures) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                n->u.lambda.captures[0] = recv;
                n->u.lambda.capture_count = 1;
                n->u.lambda.cap_descs = calloc(1, sizeof(char *));
                if (!n->u.lambda.cap_descs) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                char dbuf[512];
                n->u.lambda.cap_descs[0] =
                    dup_text(desc_of(e->u.method_ref.receiver->ty, dbuf, sizeof(dbuf)));
                if (!n->u.lambda.cap_descs[0]) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
            }
            if (!n->u.lambda.iface || !n->u.lambda.sam_name ||
                !n->u.lambda.sam_desc || !n->u.lambda.inst_desc ||
                !n->u.lambda.impl_owner ||
                !n->u.lambda.impl_name || !n->u.lambda.impl_desc) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            return n;
        }
        case AST_EX_NEG: {
            /* 字面量取负在编译期折叠：javac 也是这样把 -1 落成 iconst_m1 */
            if (e->u.operand && e->u.operand->kind == AST_EX_INT) {
                IrExpr *n = new_ir(EX_INT);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.int_value =
                    (int32_t)(0u - (uint32_t)e->u.operand->u.int_value);
                return n;
            }
            if (e->u.operand && e->u.operand->kind == AST_EX_LONG) {
                IrExpr *n = new_ir(EX_LONG);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.long_value =
                    (int64_t)(0ull - (uint64_t)e->u.operand->u.long_value);
                return n;
            }
            if (e->u.operand && e->u.operand->kind == AST_EX_FLOAT) {
                IrExpr *n = new_ir(EX_FLOAT);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.float_value = -e->u.operand->u.float_value;
                return n;
            }
            if (e->u.operand && e->u.operand->kind == AST_EX_DOUBLE) {
                IrExpr *n = new_ir(EX_DOUBLE);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.double_value = -e->u.operand->u.double_value;
                return n;
            }
            IrExpr *op = lower_expr(L, e->u.operand);
            if (!op) return NULL;
            IrExpr *n = new_ir(EX_NEG);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.operand = op;
            return n;
        }
        case AST_EX_BITNOT: {
            IrExpr *op = lower_expr(L, e->u.operand);
            if (!op) return NULL;
            IrExpr *n = new_ir(EX_BITNOT);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.operand = op;
            return n;
        }
        case AST_EX_NOT: {
            IrExpr *op = lower_expr(L, e->u.operand);
            if (!op) return NULL;
            IrExpr *n = new_ir(EX_NOT);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.operand = op;
            return n;
        }
        case AST_EX_BIN: {
            /* sema 已判定 String + x 是拼接 */
            if (e->ty.kind == AST_TY_STRING) return lower_concat(L, e);
            IrExpr *lhs = lower_expr(L, e->u.bin.lhs);
            if (!lhs) return NULL;
            IrExpr *rhs = lower_expr(L, e->u.bin.rhs);
            if (!rhs) return NULL;
            IrExpr *n = new_ir(EX_BIN);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.bin.op = map_bin(e->u.bin.op);
            n->u.bin.lhs = lhs;
            n->u.bin.rhs = rhs;
            return n;
        }
        case AST_EX_CMP: {
            IrExpr *lhs = lower_expr(L, e->u.cmp.lhs);
            if (!lhs) return NULL;
            IrExpr *rhs = lower_expr(L, e->u.cmp.rhs);
            if (!rhs) return NULL;
            IrExpr *n = new_ir(EX_CMP);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.cmp.op = map_cmp(e->u.cmp.op);
            n->u.cmp.lhs = lhs;
            n->u.cmp.rhs = rhs;
            n->u.cmp.is_ref = e->u.cmp.is_ref;
            return n;
        }
        case AST_EX_LOGIC: {
            IrExpr *lhs = lower_expr(L, e->u.logic.lhs);
            if (!lhs) return NULL;
            IrExpr *rhs = lower_expr(L, e->u.logic.rhs);
            if (!rhs) return NULL;
            IrExpr *n = new_ir(EX_LOGIC);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.logic.op = map_logic(e->u.logic.op);
            n->u.logic.lhs = lhs;
            n->u.logic.rhs = rhs;
            return n;
        }
        case AST_EX_COND: {
            IrExpr *cond = lower_expr(L, e->u.cond.cond);
            if (!cond) return NULL;
            IrExpr *then_expr = lower_expr(L, e->u.cond.then_expr);
            if (!then_expr) return NULL;
            IrExpr *else_expr = lower_expr(L, e->u.cond.else_expr);
            if (!else_expr) return NULL;
            IrExpr *n = new_ir(EX_COND);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.cond.cond = cond;
            n->u.cond.then_expr = then_expr;
            n->u.cond.else_expr = else_expr;
            n->u.cond.type = map_type(e->ty);
            return n;
        }
        case AST_EX_INCDEC: {
            IrExpr *target = lower_expr(L, e->u.incdec.operand);
            if (!target) return NULL;
            IrType vt = map_type(e->ty);
            IrType ut = (vt == TY_LONG || vt == TY_FLOAT || vt == TY_DOUBLE)
                        ? vt : TY_INT;
            IrExpr *n = new_ir(EX_INCDEC);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.incdec.target = target;
            n->u.incdec.var_type = vt;
            n->u.incdec.update_type = ut;
            n->u.incdec.delta = e->u.incdec.delta;
            n->u.incdec.prefix = e->u.incdec.prefix;
            return n;
        }
        case AST_EX_CALL: {
            IrExpr *n = new_ir(EX_CALL);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.call.owner = e->u.call.owner ? dup_text(e->u.call.owner) : NULL;
            n->u.call.decl_owner = e->u.call.decl_owner
                                       ? dup_text(e->u.call.decl_owner) : NULL;
            n->u.call.name = dup_text(e->u.call.name);
            n->u.call.desc = e->u.call.desc ? dup_text(e->u.call.desc) : NULL;
            n->u.call.invoke_kind = e->u.call.invoke_kind;
            n->u.call.owner_iface = e->u.call.owner_iface;
            n->u.call.varargs_pack_from = e->u.call.varargs_pack_from;
            n->u.call.varargs_elem = map_type(e->u.call.varargs_elem);
            n->u.call.varargs_elem_cls = NULL;
            n->u.call.checked_return_cls = NULL;
            if (e->u.call.varargs_pack_from >= 0 &&
                e->u.call.varargs_elem.kind == AST_TY_OBJECT &&
                e->u.call.varargs_elem.cls) {
                n->u.call.varargs_elem_cls = dup_text(e->u.call.varargs_elem.cls);
            }

            /* 泛型方法擦除描述符仍返回 Object；sema 按实参细化返回类型后，
               codegen 需要像 javac 一样在调用后补 checkcast。 */
            const char *refined_cls = NULL;
            char refined_arr[512];
            int need_checkcast = 0;
            if (e->ty.kind == AST_TY_STRING) {
                refined_cls = "java/lang/String";
            } else if (e->ty.kind == AST_TY_OBJECT && e->ty.cls) {
                refined_cls = e->ty.cls;
            } else if (e->ty.kind == AST_TY_STRING_ARRAY) {
                refined_cls = "[Ljava/lang/String;";
            } else if (e->ty.kind == AST_TY_STRING_ARRAY2) {
                refined_cls = "[[Ljava/lang/String;";
            } else if (e->ty.kind == AST_TY_REF_ARRAY && e->ty.cls) {
                snprintf(refined_arr, sizeof(refined_arr), "[L%s;", e->ty.cls);
                refined_cls = refined_arr;
            } else if (e->ty.kind == AST_TY_INT_ARRAY) {
                refined_cls = "[I";
            } else if (e->ty.kind == AST_TY_LONG_ARRAY) {
                refined_cls = "[J";
            } else if (e->ty.kind == AST_TY_BYTE_ARRAY) {
                refined_cls = "[B";
            } else if (e->ty.kind == AST_TY_CHAR_ARRAY) {
                refined_cls = "[C";
            } else if (e->ty.kind == AST_TY_SHORT_ARRAY) {
                refined_cls = "[S";
            } else if (e->ty.kind == AST_TY_FLOAT_ARRAY) {
                refined_cls = "[F";
            } else if (e->ty.kind == AST_TY_DOUBLE_ARRAY) {
                refined_cls = "[D";
            } else if (e->ty.kind == AST_TY_BOOL_ARRAY) {
                refined_cls = "[Z";
            }
            if (refined_cls && e->u.call.desc) {
                const char *r = strrchr(e->u.call.desc, ')');
                if (r) {
                    r++;
                    if (*r == 'L' || *r == '[') {
                        const char *q = r;
                        while (*q == '[') q++;
                        if (*q == 'L') {
                            const char *semi = strchr(q, ';');
                            q = semi ? semi + 1 : q;
                        } else if (*q && *q != ')') {
                            q++;
                        }
                        size_t len = (size_t)(q - r);
                        char refined_desc[600];
                        if (refined_cls[0] == '[')
                            snprintf(refined_desc, sizeof(refined_desc), "%s", refined_cls);
                        else
                            snprintf(refined_desc, sizeof(refined_desc), "L%s;", refined_cls);
                        if (len < 512 &&
                            (len != strlen(refined_desc) ||
                             strncmp(r, refined_desc, len) != 0)) {
                            need_checkcast = 1;
                            n->u.call.checked_return_cls = dup_text(refined_cls);
                        }
                    }
                }
            }
            if (!n->u.call.name || (e->u.call.owner && !n->u.call.owner) ||
                (e->u.call.desc && !n->u.call.desc) ||
                (need_checkcast && !n->u.call.checked_return_cls)) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            n->u.call.args = NULL;
            n->u.call.arg_count = 0;
            if (e->u.call.receiver) {
                n->u.call.receiver = lower_expr(L, e->u.call.receiver);
                if (!n->u.call.receiver) return NULL;
            }
            if (e->u.call.arg_count > 0) {
                n->u.call.args = calloc((size_t)e->u.call.arg_count, sizeof(IrExpr *));
                if (!n->u.call.args) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                for (int i = 0; i < e->u.call.arg_count; i++) {
                    n->u.call.args[i] = lower_expr(L, e->u.call.args[i]);
                    if (!n->u.call.args[i]) return NULL;
                    n->u.call.arg_count++;
                }
            }
            return n;
        }
        case AST_EX_NEW_ARRAY: {
            if (e->u.new_array.init) {
                return lower_array_init_expr(L, e->u.new_array.init, e->ty);
            }
            IrExpr *size = lower_expr(L, e->u.new_array.size);
            if (!size) return NULL;
            IrExpr *size2 = NULL;
            if (e->u.new_array.size2) {
                size2 = lower_expr(L, e->u.new_array.size2);
                if (!size2) return NULL;
            }
            IrExpr *size3 = NULL;
            if (e->u.new_array.size3) {
                size3 = lower_expr(L, e->u.new_array.size3);
                if (!size3) return NULL;
            }
            IrExpr *n = new_ir(EX_NEW_ARRAY);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.new_array.elem_type = map_type(e->u.new_array.elem_type);
            n->u.new_array.elem_cls = NULL;
            if (e->u.new_array.elem_type.kind == AST_TY_OBJECT &&
                e->u.new_array.elem_type.cls) {
                n->u.new_array.elem_cls = dup_text(e->u.new_array.elem_type.cls);
                if (!n->u.new_array.elem_cls) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
            }
            n->u.new_array.size = size;
            n->u.new_array.size2 = size2;
            n->u.new_array.size3 = size3;
            n->u.new_array.dims = e->u.new_array.dims;
            return n;
        }
        case AST_EX_ARRAY_INIT: {
            return lower_array_init_expr(L, e, e->ty);
        }
        case AST_EX_ASSIGN: {
            IrExpr *target = lower_expr(L, e->u.assign.lhs);
            if (!target) return NULL;
            IrExpr *value = lower_expr(L, e->u.assign.rhs);
            if (!value) return NULL;
            IrExpr *n = new_ir(EX_ASSIGN);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.assign.target = target;
            n->u.assign.value = value;
            n->u.assign.type = map_type(e->ty);
            n->u.assign.compound_type =
                e->u.assign.compound ? map_type(e->u.assign.compound_type) : TY_VOID;
            n->u.assign.compound_op =
                e->u.assign.compound ? (int)map_bin(e->u.assign.op) : -1;
            return n;
        }
        case AST_EX_SWITCH: {
            const AstStmt *sw = e->u.switch_expr.stmt;
            if (!sw || sw->kind != AST_ST_SWITCH) {
                fail_at(L, e->line, e->col, "invalid switch expression");
                return NULL;
            }
            IrExpr *sel = lower_expr(L, sw->expr);
            if (!sel) return NULL;
            char nm[32];
            snprintf(nm, sizeof(nm), "$swres%d", L->temp_counter++);
            int slot = locals_add(L, nm, map_type(e->ty), e->line, e->col);
            if (slot < 0) return NULL;
            int old_slot = L->cur_switch_slot;
            L->cur_switch_slot = slot;
            IrStmt *irs = calloc(1, sizeof(IrStmt));
            if (!irs) {
                L->cur_switch_slot = old_slot;
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            irs->kind = ST_SWITCH;
            irs->slot = -1;
            irs->is_switch_expr = 1;
            irs->compound_op = -1;
            irs->compound_type = TY_VOID;
            irs->line = sw->line;
            irs->col = sw->col;
            irs->expr = sel;
            int total_cases = 0;
            for (int i = 0; i < sw->case_count; i++) {
                const AstSwitchCase *ac = &sw->cases[i];
                total_cases += ac->is_default ? 1
                    : (ac->label_count > 0 ? ac->label_count : 1);
            }
            irs->case_count = 0;
            if (total_cases > 0) {
                irs->cases = calloc((size_t)total_cases, sizeof(IrSwitchCase));
                if (!irs->cases) {
                    L->cur_switch_slot = old_slot;
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
            }
            for (int i = 0; i < sw->case_count; i++) {
                const AstSwitchCase *ac = &sw->cases[i];
                IrBlock body;
                if (lower_block(L, &ac->body, &body, 1) != 0) {
                    L->cur_switch_slot = old_slot;
                    return NULL;
                }
                int nlab = ac->is_default ? 1
                    : (ac->label_count > 0 ? ac->label_count : 1);
                for (int k = 0; k < nlab; k++) {
                    IrSwitchCase *ic = &irs->cases[irs->case_count++];
                    ic->is_default = ac->is_default;
                    if (ac->is_default) {
                        ic->value = 0;
                    } else if (ac->label_values) {
                        ic->value = ac->label_values[k];
                    } else {
                        ic->value = ac->value;
                    }
                    ic->body = body;
                }
            }
            L->cur_switch_slot = old_slot;
            IrExpr *n = new_ir(EX_SWITCH);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.switch_expr.stmt = irs;
            n->u.switch_expr.slot = slot;
            n->u.switch_expr.type = map_type(e->ty);
            return n;
        }
        case AST_EX_ARRAY_LOAD: {
            IrExpr *arr = lower_expr(L, e->u.at.array);
            if (!arr) return NULL;
            IrExpr *idx = lower_expr(L, e->u.at.index);
            if (!idx) return NULL;
            IrExpr *n = new_ir(EX_ARRAY_LOAD);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.at.array = arr;
            n->u.at.index = idx;
            return n;
        }
        case AST_EX_ARRAY_LENGTH: {
            IrExpr *op = lower_expr(L, e->u.operand);
            if (!op) return NULL;
            IrExpr *n = new_ir(EX_ARRAY_LENGTH);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.operand = op;
            return n;
        }
        case AST_EX_NEW_OBJECT: {
            IrExpr *n = new_ir(EX_NEW);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.new_object.cls = dup_text(e->u.new_object.cls);
            n->u.new_object.desc = e->u.new_object.desc
                                       ? dup_text(e->u.new_object.desc) : NULL;
            n->u.new_object.varargs_pack_from = e->u.new_object.varargs_pack_from;
            n->u.new_object.varargs_elem = map_type(e->u.new_object.varargs_elem);
            n->u.new_object.varargs_elem_cls = NULL;
            if (e->u.new_object.varargs_pack_from >= 0 &&
                e->u.new_object.varargs_elem.kind == AST_TY_OBJECT &&
                e->u.new_object.varargs_elem.cls) {
                n->u.new_object.varargs_elem_cls =
                    dup_text(e->u.new_object.varargs_elem.cls);
            }
            if (!n->u.new_object.cls) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            if (e->u.new_object.arg_count > 0) {
                n->u.new_object.args =
                    calloc((size_t)e->u.new_object.arg_count, sizeof(IrExpr *));
                if (!n->u.new_object.args) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                for (int i = 0; i < e->u.new_object.arg_count; i++) {
                    n->u.new_object.args[i] = lower_expr(L, e->u.new_object.args[i]);
                    if (!n->u.new_object.args[i]) return NULL;
                    n->u.new_object.arg_count++;
                }
            }
            return n;
        }
        case AST_EX_SUPER:
        case AST_EX_IFACE_SUPER: {
            /* super / I.super 都不是值，就是「以某个父类型看待的 this」；
               到底按哪个类型调用由 call.decl_owner 决定 */
            IrExpr *n = this_local_expr(L, e->line, e->col);
            if (!n) return NULL;
            n->local_type = TY_OBJECT;
            return n;
        }
        case AST_EX_FIELD: {
            /* Type.NAME：静态字段读取。实例限定时保留接收者，供 codegen 先求值再 getstatic。 */
            if (e->u.field.is_static) {
                IrExpr *n = new_ir(EX_STATIC);
                if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                n->u.field.object = NULL;
                if (e->u.field.via_instance && e->u.field.object) {
                    n->u.field.object = lower_expr(L, e->u.field.object);
                    if (!n->u.field.object) return NULL;
                }
                n->u.field.owner = e->u.field.decl_owner
                                       ? dup_text(e->u.field.decl_owner) : NULL;
                n->u.field.name = dup_text(e->u.field.name);
                n->u.field.type = map_type(e->ty);
                n->u.field.desc = e->u.field.desc
                                       ? dup_text(e->u.field.desc)
                                       : dup_desc(e->ty);
                n->u.field.checkcast_cls = lower_field_checkcast(e);
                if (!n->u.field.name || !n->u.field.desc) {
                    fail_at(L, e->line, e->col, "out of memory");
                    return NULL;
                }
                return n;
            }
            IrExpr *obj = lower_expr(L, e->u.field.object);
            if (!obj) return NULL;
            IrExpr *n = new_ir(EX_FIELD);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.field.object = obj;
            n->u.field.name = dup_text(e->u.field.name);
            n->u.field.owner = e->u.field.decl_owner
                                   ? dup_text(e->u.field.decl_owner) : NULL;
            n->u.field.type = map_type(e->ty);
            n->u.field.desc = e->u.field.desc
                                   ? dup_text(e->u.field.desc)
                                   : dup_desc(e->ty);
            n->u.field.checkcast_cls = lower_field_checkcast(e);
            if (!n->u.field.name || !n->u.field.desc) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            return n;
        }
        case AST_EX_CLASS_LIT: {
            IrExpr *n = new_ir(EX_CLASS_LIT);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.string = e->u.class_lit.binary_name
                              ? dup_text(e->u.class_lit.binary_name) : NULL;
            if (!n->u.string) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            n->local_type = TY_OBJECT;
            return n;
        }
        case AST_EX_NULL: {
            IrExpr *n = new_ir(EX_NULL);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            return n;
        }
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST: {
            IrExpr *op = lower_expr(L, e->u.typeop.operand);
            if (!op) return NULL;
            IrExpr *n = new_ir(e->kind == AST_EX_INSTANCEOF ? EX_INSTANCEOF : EX_CAST);
            if (!n) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
            n->u.typeop.operand = op;
            n->u.typeop.type_name = e->u.typeop.type_name
                                        ? dup_text(e->u.typeop.type_name) : NULL;
            n->u.typeop.slot = -1;
            if (e->kind == AST_EX_INSTANCEOF && e->u.typeop.pattern_name &&
                e->u.typeop.type_name) {
                int pslot = locals_add_cls(L, e->u.typeop.pattern_name,
                                           TY_OBJECT, e->u.typeop.type_name,
                                           e->line, e->col);
                if (pslot < 0) return NULL;
                n->u.typeop.slot = pslot;
                IrMethod *pm = L->method;
                if (pm->pattern_slot_count >= pm->pattern_slot_cap) {
                    int cap = pm->pattern_slot_cap ? pm->pattern_slot_cap * 2 : 4;
                    int *tmp = realloc(pm->pattern_slots,
                                       (size_t)cap * sizeof(*tmp));
                    if (!tmp) { fail_at(L, e->line, e->col, "out of memory"); return NULL; }
                    pm->pattern_slots = tmp;
                    pm->pattern_slot_cap = cap;
                }
                pm->pattern_slots[pm->pattern_slot_count++] = pslot;
            }
            if (e->u.typeop.type_name && !n->u.typeop.type_name) {
                fail_at(L, e->line, e->col, "out of memory");
                return NULL;
            }
            return n;
        }
    }
    fail_at(L, e->line, e->col, "unsupported expression");
    return NULL;
}

static int attach_ir_label(IrStmt *st, const char *name) {
    char **tmp = realloc(st->labels,
                         (size_t)(st->label_count + 1) * sizeof(*tmp));
    if (!tmp) return -1;
    st->labels = tmp;
    st->labels[st->label_count] = dup_text(name);
    if (!st->labels[st->label_count]) return -1;
    st->label_count++;
    return 0;
}

static int lower_stmt(Lower *L, const AstStmt *s, IrStmt *out);

static int lower_for(Lower *L, const AstStmt *s, IrStmt *out) {
    /* for 自带一层作用域：循环变量在循环结束后不可见 */
    int mark = L->method->locals.count;
    if (scope_push(L, mark) != 0) {
        fail_at(L, s->line, s->col, "out of memory");
        return -1;
    }

    IrBlock init_block = {0};
    IrBlock update_block = {0};
    if (s->for_init) {
        IrStmt init;
        if (lower_stmt(L, s->for_init, &init) != 0) {
            scope_pop(L);
            free(init_block.items);
            return -1;
        }
        if (block_append(&init_block, &init) != 0) {
            fail_at(L, s->line, s->col, "out of memory");
            scope_pop(L);
            free(init_block.items);
            return -1;
        }
    }

    IrExpr *cond = NULL;
    if (s->for_cond) {
        cond = lower_expr(L, s->for_cond);
        if (!cond) {
            scope_pop(L);
            free(init_block.items);
            return -1;
        }
    }

    IrBlock body = {0};
    if (lower_block(L, &s->for_body, &body, 1) != 0) {
        scope_pop(L);
        free(init_block.items);
        free(body.items);
        return -1;
    }

    if (s->for_update) {
        IrStmt upd;
        if (lower_stmt(L, s->for_update, &upd) != 0) {
            scope_pop(L);
            free(init_block.items);
            free(body.items);
            return -1;
        }
        if (block_append(&update_block, &upd) != 0) {
            fail_at(L, s->line, s->col, "out of memory");
            scope_pop(L);
            free(init_block.items);
            free(update_block.items);
            free(body.items);
            return -1;
        }
    }

    scope_pop(L);
    out->kind = ST_FOR;
    out->slot = -1;
    out->line = s->line;
    out->col = s->col;
    out->expr = NULL;
    out->for_init_block = init_block;
    out->for_cond = cond;
    out->for_update_block = update_block;
    out->then_block = body;
    return 0;
}

static IrStmt *alloc_ir_stmt(IrStmtKind kind, int line, int col) {
    IrStmt *st = calloc(1, sizeof(IrStmt));
    if (!st) return NULL;
    st->kind = kind;
    st->slot = -1;
    st->compound_op = -1;
    st->compound_type = TY_VOID;
    st->line = line;
    st->col = col;
    return st;
}

static IrExpr *make_local_expr(int slot, IrType type) {
    IrExpr *e = new_ir(EX_LOCAL);
    if (!e) return NULL;
    e->u.slot = slot;
    e->local_type = type;
    return e;
}

static IrExpr *make_int_expr(int value) {
    IrExpr *e = new_ir(EX_INT);
    if (!e) return NULL;
    e->u.int_value = value;
    return e;
}

static int lower_foreach(Lower *L, const AstStmt *s, IrStmt *out) {
    IrExpr *arr_e = lower_expr(L, s->expr);
    if (!arr_e) return -1;
    AstTypeRef arr_ty = s->expr ? s->expr->ty : ast_ty_builtin(AST_TY_OBJECT);
    if (!ast_ty_is_array(arr_ty)) {
        if (arr_ty.kind != AST_TY_OBJECT) {
            fail_at(L, s->line, s->col, "for-each requires an array or Iterable expression");
            return -1;
        }
        /* Iterable 迭代协议：Iterator it = src.iterator(); while (it.hasNext()) { T v = (T) it.next(); body } */
        char itn[32];
        snprintf(itn, sizeof(itn), "$feIt%d", L->temp_counter++);
        int it_slot = locals_add_cls(L, itn, TY_OBJECT, "java/util/Iterator", s->line, s->col);
        if (it_slot < 0) return -1;

        IrExpr *it_decl = new_ir(EX_CALL);
        if (!it_decl) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        it_decl->u.call.owner = dup_text("java/lang/Iterable");
        it_decl->u.call.decl_owner = dup_text("java/lang/Iterable");
        it_decl->u.call.name = dup_text("iterator");
        it_decl->u.call.desc = dup_text("()Ljava/util/Iterator;");
        it_decl->u.call.receiver = arr_e;
        it_decl->u.call.invoke_kind = IR_CALL_INTERFACE;
        it_decl->u.call.owner_iface = 1;
        it_decl->u.call.varargs_pack_from = -1;

        IrStmt *decl_it = alloc_ir_stmt(ST_DECL, s->line, s->col);
        if (!decl_it || !it_decl->u.call.owner || !it_decl->u.call.name ||
            !it_decl->u.call.desc) {
            fail_at(L, s->line, s->col, "out of memory");
            return -1;
        }
        decl_it->slot = it_slot;
        decl_it->type = TY_OBJECT;
        decl_it->expr = it_decl;

        IrExpr *has_next = new_ir(EX_CALL);
        if (!has_next) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        has_next->u.call.owner = dup_text("java/util/Iterator");
        has_next->u.call.decl_owner = dup_text("java/util/Iterator");
        has_next->u.call.name = dup_text("hasNext");
        has_next->u.call.desc = dup_text("()Z");
        has_next->u.call.receiver = make_local_expr(it_slot, TY_OBJECT);
        has_next->u.call.invoke_kind = IR_CALL_INTERFACE;
        has_next->u.call.owner_iface = 1;
        has_next->u.call.varargs_pack_from = -1;
        if (!has_next->u.call.receiver || !has_next->u.call.name ||
            !has_next->u.call.desc) {
            fail_at(L, s->line, s->col, "out of memory");
            return -1;
        }

        IrType elem_ir = map_type(s->type);
        char vdesc[512];
        const char *vcls = NULL;
        if (s->type.kind == AST_TY_STRING) {
            vcls = "java/lang/String";
        } else if (s->type.kind == AST_TY_OBJECT && s->type.cls) {
            vcls = s->type.cls;
        } else {
            const char *d = desc_of(s->type, vdesc, sizeof(vdesc));
            if (d && d[0] == '[') {
                vcls = d;
            } else if (d && d[0] == 'L') {
                size_t dl = strlen(d);
                if (dl >= 2 && d[dl - 1] == ';') {
                    vdesc[dl - 1] = '\0';
                    vcls = d + 1;
                }
            }
        }
        int var_slot = locals_add_cls(L, s->name, elem_ir, vcls, s->line, s->col);
        if (var_slot < 0) return -1;

        IrExpr *next_call = new_ir(EX_CALL);
        if (!next_call) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        next_call->u.call.owner = dup_text("java/util/Iterator");
        next_call->u.call.decl_owner = dup_text("java/util/Iterator");
        next_call->u.call.name = dup_text("next");
        next_call->u.call.desc = dup_text("()Ljava/lang/Object;");
        next_call->u.call.receiver = make_local_expr(it_slot, TY_OBJECT);
        next_call->u.call.invoke_kind = IR_CALL_INTERFACE;
        next_call->u.call.owner_iface = 1;
        next_call->u.call.varargs_pack_from = -1;
        if (!next_call->u.call.receiver || !next_call->u.call.name ||
            !next_call->u.call.desc) {
            fail_at(L, s->line, s->col, "out of memory");
            return -1;
        }
        IrExpr *next_val = next_call;
        if (vcls) {
            IrExpr *cast = new_ir(EX_CAST);
            if (!cast) {
                fail_at(L, s->line, s->col, "out of memory");
                return -1;
            }
            cast->u.typeop.operand = next_call;
            cast->u.typeop.type_name = dup_text(vcls);
            cast->u.typeop.slot = -1;
            if (!cast->u.typeop.type_name) {
                fail_at(L, s->line, s->col, "out of memory");
                return -1;
            }
            next_val = cast;
        }
        IrStmt *decl_var = alloc_ir_stmt(ST_DECL, s->line, s->col);
        if (!decl_var) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        decl_var->slot = var_slot;
        decl_var->type = elem_ir;
        decl_var->expr = next_val;

        IrBlock user_body;
        if (lower_block(L, &s->then_block, &user_body, 1) != 0) return -1;
        IrBlock loop_body;
        loop_body.items = calloc((size_t)user_body.count + 1, sizeof(IrStmt));
        if (!loop_body.items) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        loop_body.items[0] = *decl_var;
        free(decl_var);
        for (int i = 0; i < user_body.count; i++) loop_body.items[i + 1] = user_body.items[i];
        loop_body.count = user_body.count + 1;
        free(user_body.items);

        IrStmt *while_st = alloc_ir_stmt(ST_WHILE, s->line, s->col);
        if (!while_st) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        while_st->slot = -1;
        while_st->type = TY_VOID;
        while_st->compound_op = -1;
        while_st->compound_type = TY_VOID;
        while_st->expr = has_next;
        while_st->then_block = loop_body;

        IrBlock items_blk;
        items_blk.items = calloc(2, sizeof(IrStmt));
        if (!items_blk.items) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
        items_blk.items[0] = *decl_it;
        items_blk.items[1] = *while_st;
        items_blk.count = 2;
        free(decl_it);
        free(while_st);

        out->kind = ST_BLOCK;
        out->slot = -1;
        out->type = TY_VOID;
        out->compound_op = -1;
        out->compound_type = TY_VOID;
        out->then_block = items_blk;
        return 0;
    }
    IrType arr_ir = map_type(arr_ty);
    const char *cls = NULL;
    if (arr_ty.kind == AST_TY_OBJECT || arr_ty.kind == AST_TY_REF_ARRAY ||
        arr_ty.kind == AST_TY_REF_ARRAY2 || arr_ty.kind == AST_TY_REF_ARRAY3) {
        cls = arr_ty.cls;
    }
    char an[32], in[32];
    snprintf(an, sizeof(an), "$feArr%d", L->temp_counter++);
    snprintf(in, sizeof(in), "$feIdx%d", L->temp_counter++);
    int arr_slot = locals_add_cls(L, an, arr_ir, cls, s->line, s->col);
    if (arr_slot < 0) return -1;
    int idx_slot = locals_add(L, in, TY_INT, s->line, s->col);
    if (idx_slot < 0) return -1;

    IrStmt *decl_arr = alloc_ir_stmt(ST_DECL, s->line, s->col);
    IrStmt *decl_idx = alloc_ir_stmt(ST_DECL, s->line, s->col);
    if (!decl_arr || !decl_idx) {
        fail_at(L, s->line, s->col, "out of memory");
        return -1;
    }
    decl_arr->slot = arr_slot;
    decl_arr->type = arr_ir;
    decl_arr->expr = arr_e;
    decl_idx->slot = idx_slot;
    decl_idx->type = TY_INT;
    decl_idx->expr = make_int_expr(0);
    if (!decl_idx->expr) { fail_at(L, s->line, s->col, "out of memory"); return -1; }

    IrExpr *arr_cond = make_local_expr(arr_slot, arr_ir);
    IrExpr *len_e = new_ir(EX_ARRAY_LENGTH);
    IrExpr *idx_c = make_local_expr(idx_slot, TY_INT);
    IrExpr *idx_c2 = make_local_expr(idx_slot, TY_INT);
    IrExpr *cmp = new_ir(EX_CMP);
    if (!arr_cond || !len_e || !idx_c || !idx_c2 || !cmp) {
        fail_at(L, s->line, s->col, "out of memory");
        return -1;
    }
    len_e->u.operand = arr_cond;
    cmp->u.cmp.op = CMP_LT;
    cmp->u.cmp.lhs = idx_c;
    cmp->u.cmp.rhs = len_e;
    cmp->u.cmp.is_ref = 0;

    IrBlock init_block;
    init_block.items = calloc(2, sizeof(IrStmt));
    if (!init_block.items) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
    init_block.count = 2;
    init_block.items[0] = *decl_arr;
    init_block.items[1] = *decl_idx;
    free(decl_arr);
    free(decl_idx);

    IrType elem_ir = map_type(s->type);
    const char *vcls = NULL;
    if (s->type.kind == AST_TY_OBJECT || s->type.kind == AST_TY_REF_ARRAY ||
        s->type.kind == AST_TY_REF_ARRAY2 || s->type.kind == AST_TY_REF_ARRAY3) {
        vcls = s->type.cls;
    }
    int var_slot = locals_add_cls(L, s->name, elem_ir, vcls, s->line, s->col);
    if (var_slot < 0) return -1;
    IrExpr *arr_b = make_local_expr(arr_slot, arr_ir);
    IrExpr *idx_b = make_local_expr(idx_slot, TY_INT);
    IrExpr *load = new_ir(EX_ARRAY_LOAD);
    if (!arr_b || !idx_b || !load) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
    load->u.at.array = arr_b;
    load->u.at.index = idx_b;
    IrStmt *decl_var = alloc_ir_stmt(ST_DECL, s->line, s->col);
    if (!decl_var) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
    decl_var->slot = var_slot;
    decl_var->type = elem_ir;
    decl_var->expr = load;

    IrBlock user_body;
    if (lower_block(L, &s->then_block, &user_body, 1) != 0) return -1;
    IrBlock loop_body;
    loop_body.items = calloc((size_t)user_body.count + 1, sizeof(IrStmt));
    if (!loop_body.items) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
    loop_body.items[0] = *decl_var;
    free(decl_var);
    for (int i = 0; i < user_body.count; i++) loop_body.items[i + 1] = user_body.items[i];
    loop_body.count = user_body.count + 1;
    free(user_body.items);

    IrExpr *idx_u = make_local_expr(idx_slot, TY_INT);
    IrExpr *one = make_int_expr(1);
    IrExpr *add = new_ir(EX_BIN);
    IrStmt *upd = alloc_ir_stmt(ST_ASSIGN, s->line, s->col);
    if (!idx_u || !one || !add || !upd) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
    add->u.bin.op = OP_ADD;
    add->u.bin.lhs = idx_u;
    add->u.bin.rhs = one;
    upd->slot = idx_slot;
    upd->type = TY_INT;
    upd->expr = add;
    IrBlock update_block;
    update_block.items = upd;
    update_block.count = 1;

    out->kind = ST_FOR;
    out->slot = -1;
    out->type = TY_VOID;
    out->compound_op = -1;
    out->compound_type = TY_VOID;
    out->for_init_block = init_block;
    out->for_cond = cmp;
    out->then_block = loop_body;
    out->for_update_block = update_block;
    return 0;
}

static int lower_stmt(Lower *L, const AstStmt *s, IrStmt *out) {
    memset(out, 0, sizeof(*out));
    out->slot = -1;
    out->line = s->line;
    out->col = s->col;
    out->compound_op = s->is_compound ? (int)s->compound_op : -1;
    out->compound_type = s->is_compound ? map_type(s->compound_type) : TY_VOID;

    switch (s->kind) {
        case AST_ST_PRINT: {
            IrExpr *e = s->expr ? lower_expr(L, s->expr) : NULL;
            if (s->expr && !e) return -1;
            out->kind = ST_PRINT;
            out->expr = e;
            out->print_err = s->print_err;
            out->print_no_newline = s->print_no_newline;
            return 0;
        }
        case AST_ST_RETURN: {
            IrExpr *e = NULL;
            if (s->expr) {
                e = lower_expr(L, s->expr);
                if (!e) return -1;
            }
            out->kind = ST_RETURN;
            out->expr = e;
            return 0;
        }
        case AST_ST_EXPR: {
            IrExpr *e = lower_expr(L, s->expr);
            if (!e) return -1;
            out->kind = ST_EXPR;
            out->expr = e;
            return 0;
        }
        case AST_ST_IF: {
            IrExpr *cond = lower_expr(L, s->expr);
            if (!cond) return -1;
            out->kind = ST_IF;
            out->expr = cond;
            if (lower_block(L, &s->then_block, &out->then_block, 1) != 0) return -1;
            if (s->else_block.count > 0) {
                if (lower_block(L, &s->else_block, &out->else_block, 1) != 0) return -1;
            }
            return 0;
        }
        case AST_ST_WHILE: {
            IrExpr *cond = lower_expr(L, s->expr);
            if (!cond) return -1;
            out->kind = ST_WHILE;
            out->expr = cond;
            if (lower_block(L, &s->then_block, &out->then_block, 1) != 0) return -1;
            return 0;
        }
        case AST_ST_DO: {
            IrExpr *cond = lower_expr(L, s->expr);
            if (!cond) return -1;
            out->kind = ST_DO;
            out->expr = cond;
            if (lower_block(L, &s->then_block, &out->then_block, 1) != 0) return -1;
            return 0;
        }
        case AST_ST_LABEL: {
            const AstStmt *ult = s->labeled_stmt;
            while (ult && ult->kind == AST_ST_LABEL) ult = ult->labeled_stmt;
            if (ult && (ult->kind == AST_ST_WHILE || ult->kind == AST_ST_DO ||
                        ult->kind == AST_ST_FOR || ult->kind == AST_ST_SWITCH)) {
                if (lower_stmt(L, s->labeled_stmt, out) != 0) return -1;
                if (out->kind != ST_WHILE && out->kind != ST_DO &&
                    out->kind != ST_FOR && out->kind != ST_SWITCH) {
                    fail_at(L, s->line, s->col, "internal error: labeled target");
                    return -1;
                }
                if (attach_ir_label(out, s->label) != 0) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                return 0;
            }
            out->kind = ST_LABEL;
            out->label = dup_text(s->label);
            if (!out->label) {
                fail_at(L, s->line, s->col, "out of memory");
                return -1;
            }
            {
                IrStmt child;
                if (lower_stmt(L, s->labeled_stmt, &child) != 0) return -1;
                out->then_block.items = calloc(1, sizeof(IrStmt));
                if (!out->then_block.items) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                out->then_block.items[0] = child;
                out->then_block.count = 1;
            }
            return 0;
        }
        case AST_ST_SWITCH: {
            IrExpr *sel = lower_expr(L, s->expr);
            if (!sel) return -1;
            out->kind = ST_SWITCH;
            out->expr = sel;
            out->case_count = s->case_count;
            if (s->case_count > 0) {
                out->cases = calloc((size_t)s->case_count, sizeof(IrSwitchCase));
                if (!out->cases) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                for (int i = 0; i < s->case_count; i++) {
                    out->cases[i].value = s->cases[i].value;
                    out->cases[i].is_default = s->cases[i].is_default;
                    if (lower_block(L, &s->cases[i].body, &out->cases[i].body, 1) != 0) {
                        return -1;
                    }
                    /* JLS 14.11.1：case ... -> 语句臂执行完必须直接跳出 switch，
                       不能像传统冒号 case 一样贯穿到下一臂。 */
                    if (s->cases[i].arrow) {
                        IrBlock *cb = &out->cases[i].body;
                        IrStmt *ni = realloc(cb->items,
                            (size_t)(cb->count + 1) * sizeof(IrStmt));
                        if (!ni) {
                            fail_at(L, s->line, s->col, "out of memory");
                            return -1;
                        }
                        cb->items = ni;
                        memset(&cb->items[cb->count], 0, sizeof(IrStmt));
                        cb->items[cb->count].kind = ST_BREAK;
                        cb->items[cb->count].line = s->cases[i].line;
                        cb->items[cb->count].col = s->cases[i].col;
                        cb->count++;
                    }
                }
            }
            return 0;
        }
        case AST_ST_BREAK:
            out->kind = ST_BREAK;
            if (s->label) {
                out->label = dup_text(s->label);
                if (!out->label) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
            }
            return 0;
        case AST_ST_CONTINUE:
            out->kind = ST_CONTINUE;
            if (s->label) {
                out->label = dup_text(s->label);
                if (!out->label) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
            }
            return 0;
        case AST_ST_THROW: {
            IrExpr *e = lower_expr(L, s->expr);
            if (!e) return -1;
            out->kind = ST_THROW;
            out->expr = e;
            return 0;
        }
        case AST_ST_SYNC: {
            /* synchronized (e) { B } → { T t=e; monitorenter t; try B finally monitorexit t; } */
            IrExpr *lock = lower_expr(L, s->expr);
            if (!lock) return -1;
            int slot = locals_add(L, "$sync", TY_OBJECT, s->line, s->col);
            if (slot < 0) return -1;
            IrStmt *items = calloc(3, sizeof(IrStmt));
            if (!items) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
            items[0].kind = ST_DECL;
            items[0].slot = slot;
            items[0].type = TY_OBJECT;
            items[0].expr = lock;
            items[0].line = s->line;
            items[0].col = s->col;
            {
                IrExpr *ld = new_ir(EX_LOCAL);
                if (!ld) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
                ld->u.slot = slot;
                ld->local_type = TY_OBJECT;
                items[1].kind = ST_MONITORENTER;
                items[1].expr = ld;
                items[1].line = s->line;
                items[1].col = s->col;
            }
            items[2].kind = ST_TRY;
            items[2].catch_count = 0;
            items[2].catches = NULL;
            items[2].has_finally = 1;
            items[2].line = s->line;
            items[2].col = s->col;
            if (lower_block(L, &s->then_block, &items[2].then_block, 1) != 0) return -1;
            {
                int fslot = locals_add(L, "$syncExc", TY_OBJECT, s->line, s->col);
                if (fslot < 0) return -1;
                items[2].finally_slot = fslot;
                IrStmt *fx = calloc(1, sizeof(IrStmt));
                IrExpr *ld = new_ir(EX_LOCAL);
                if (!fx || !ld) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
                ld->u.slot = slot;
                ld->local_type = TY_OBJECT;
                fx->kind = ST_MONITOREXIT;
                fx->expr = ld;
                fx->line = s->line;
                fx->col = s->col;
                items[2].finally_block.items = fx;
                items[2].finally_block.count = 1;
            }
            out->kind = ST_BLOCK;
            out->then_block.items = items;
            out->then_block.count = 3;
            return 0;
        }
        case AST_ST_TRY: {
            int has_res = s->resource_count > 0;
            if (has_res) {
                int mark = L->method->locals.count;
                if (scope_push(L, mark) != 0) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                out->resources = calloc((size_t)s->resource_count, sizeof(IrResource));
                if (!out->resources) {
                    fail_at(L, s->line, s->col, "out of memory");
                    scope_pop(L);
                    return -1;
                }
                out->resource_count = s->resource_count;
                for (int i = 0; i < s->resource_count; i++) {
                    const AstResource *r = &s->resources[i];
                    if (r->is_var_ref) {
                        int rslot = locals_find(&L->method->locals, r->var_name);
                        if (rslot < 0) {
                            fail_at(L, r->line, r->col,
                                    "internal error: unresolved resource variable");
                            scope_pop(L);
                            return -1;
                        }
                        out->resources[i].slot = rslot;
                        out->resources[i].init = NULL;
                    } else {
                        IrExpr *init = lower_expr(L, r->init);
                        if (!init) {
                            scope_pop(L);
                            return -1;
                        }
                        IrType rty = map_type(r->type);
                        int rslot = locals_add_cls(L, r->var_name, rty,
                                                   dup_type_cls(r->type),
                                                   r->line, r->col);
                        if (rslot < 0) {
                            scope_pop(L);
                            return -1;
                        }
                        out->resources[i].slot = rslot;
                        out->resources[i].init = init;
                    }
                }
            }
            if (lower_block(L, &s->try_block, &out->then_block, 1) != 0) {
                if (has_res) scope_pop(L);
                return -1;
            }
            if (has_res) {
                int eslot = locals_add(L, "$resExc", TY_OBJECT, s->line, s->col);
                if (eslot < 0) {
                    scope_pop(L);
                    return -1;
                }
                out->resource_exc_slot = eslot;
            } else {
                out->resource_exc_slot = -1;
            }
            out->kind = ST_TRY;
            out->catch_count = s->catch_count;
            out->has_finally = s->has_finally;
            out->finally_slot = -1;
            out->catches = NULL;
            if (s->catch_count > 0) {
                out->catches = calloc((size_t)s->catch_count, sizeof(IrCatch));
                if (!out->catches) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                for (int i = 0; i < s->catch_count; i++) {
                    AstCatch *ac = &s->catches[i];
                    out->catches[i].type_count = ac->type_count;
                    out->catches[i].type_names =
                        calloc((size_t)ac->type_count, sizeof(char *));
                    if (!out->catches[i].type_names) {
                        fail_at(L, ac->line, ac->col, "out of memory");
                        return -1;
                    }
                    for (int j = 0; j < ac->type_count; j++) {
                        out->catches[i].type_names[j] =
                            dup_text(ac->type_names[j]);
                        if (!out->catches[i].type_names[j]) {
                            fail_at(L, ac->line, ac->col, "out of memory");
                            return -1;
                        }
                    }
                    out->catches[i].var_name = dup_text(ac->var_name);
                    if (!out->catches[i].var_name) {
                        fail_at(L, ac->line, ac->col, "out of memory");
                        return -1;
                    }
                    int mark = L->method->locals.count;
                    if (scope_push(L, mark) != 0) {
                        fail_at(L, ac->line, ac->col, "out of memory");
                        return -1;
                    }
                    int slot = locals_add(L, ac->var_name, TY_OBJECT, ac->line, ac->col);
                    if (slot < 0) {
                        scope_pop(L);
                        return -1;
                    }
                    out->catches[i].slot = slot;
                    if (lower_block(L, &ac->body, &out->catches[i].body, 0) != 0) {
                        scope_pop(L);
                        return -1;
                    }
                    scope_pop(L);
                }
            }
            if (s->has_finally) {
                int fslot = locals_add(L, "$finExc", TY_OBJECT, s->line, s->col);
                if (fslot < 0) return -1;
                out->finally_slot = fslot;
                if (lower_block(L, &s->finally_block, &out->finally_block, 1) != 0) return -1;
            }
            if (has_res) scope_pop(L);
            return 0;
        }
        case AST_ST_BLOCK: {
            out->kind = ST_BLOCK;
            if (lower_block(L, &s->then_block, &out->then_block, 1) != 0) return -1;
            return 0;
        }
        case AST_ST_FOR:
            return lower_for(L, s, out);
        case AST_ST_DECL: {
            IrType type = map_type(s->type);
            const char *cls = NULL;
            if (s->type.kind == AST_TY_OBJECT || s->type.kind == AST_TY_REF_ARRAY ||
                s->type.kind == AST_TY_REF_ARRAY2 || s->type.kind == AST_TY_REF_ARRAY3) {
                cls = s->type.cls;
            }
            int slot = locals_add_cls(L, s->name, type, cls, s->line, s->col);
            if (slot < 0) return -1;
            /* 无初始化式的局部声明（如 `MessageDigest digest;`）不产生值，
               只占槽位；后续赋值由 ST_ASSIGN 生成。 */
            IrExpr *e = s->expr ? lower_expr(L, s->expr) : NULL;
            if (s->expr && !e) return -1;
            out->kind = ST_DECL;
            out->slot = slot;
            out->type = type;
            out->expr = e;
            return 0;
        }
        case AST_ST_ASSIGN: {
            IrExpr *e = lower_expr(L, s->expr);
            if (!e) return -1;
            if (s->name_is_field == 2) {
                IrExpr *obj = this_local_expr(L, s->line, s->col);
                if (!obj) return -1;
                out->kind = ST_FIELD_STORE;
                out->object = obj;
                out->field_name = dup_text(s->name);
                out->type = map_type(s->type);
                out->field_desc = s->field_desc ? dup_text(s->field_desc)
                                                : dup_desc(s->type);
                out->expr = e;
                if (!out->field_name) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                return 0;
            }
            if (s->name_is_field == 1) {
                out->kind = ST_STATIC_STORE;
                out->field_name = dup_text(s->name);
                out->type = map_type(s->type);
                out->field_desc = s->field_desc ? dup_text(s->field_desc)
                                                : dup_desc(s->type);
                out->expr = e;
                if (!out->field_name) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                return 0;
            }
            int slot = locals_find(&L->method->locals, s->name);
            if (slot < 0) {
                fail_at(L, s->line, s->col, "internal error: unresolved name");
                return -1;
            }
            out->kind = ST_ASSIGN;
            out->slot = slot;
            out->type = L->method->locals.types[slot - L->method->locals.base];
            out->expr = e;
            return 0;
        }
        case AST_ST_FIELD_STORE: {
            if (s->name_is_field == 1) {
                /* Type.NAME = v：静态字段写入，没有接收者 */
                out->kind = ST_STATIC_STORE;
                out->field_name = dup_text(s->name);
                out->field_owner = s->field_owner ? dup_text(s->field_owner) : NULL;
                out->type = map_type(s->type);
                out->field_desc = s->field_desc ? dup_text(s->field_desc)
                                                : dup_desc(s->type);
                out->expr = lower_expr(L, s->expr);
                if (!out->expr || !out->field_name) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                return 0;
            }
            IrExpr *obj = lower_expr(L, s->object);
            if (!obj) return -1;
            IrExpr *value = lower_expr(L, s->expr);
            if (!value) return -1;
            out->kind = ST_FIELD_STORE;
            out->object = obj;
            out->field_name = dup_text(s->name);
            out->field_owner = s->field_owner ? dup_text(s->field_owner) : NULL;
            out->type = map_type(s->type);
            out->field_desc = s->field_desc ? dup_text(s->field_desc)
                                            : dup_desc(s->type);
            out->expr = value;
            if (!out->field_name) {
                fail_at(L, s->line, s->col, "out of memory");
                return -1;
            }
            return 0;
        }
        case AST_ST_CTOR_CALL: {
            out->kind = ST_CTOR_CALL;
            out->ctor_owner = dup_text(s->ctor_owner);
            out->ctor_desc = dup_text(s->ctor_desc);
            out->ctor_varargs_pack_from = s->ctor_varargs_pack_from;
            out->ctor_varargs_elem = map_type(s->ctor_varargs_elem);
            out->ctor_varargs_elem_cls = NULL;
            if (s->ctor_varargs_pack_from >= 0 &&
                s->ctor_varargs_elem.kind == AST_TY_OBJECT &&
                s->ctor_varargs_elem.cls) {
                out->ctor_varargs_elem_cls = dup_text(s->ctor_varargs_elem.cls);
            }
            if (!out->ctor_owner || !out->ctor_desc) {
                fail_at(L, s->line, s->col, "out of memory");
                return -1;
            }
            if (s->arg_count > 0) {
                out->args = calloc((size_t)s->arg_count, sizeof(IrExpr *));
                if (!out->args) {
                    fail_at(L, s->line, s->col, "out of memory");
                    return -1;
                }
                for (int i = 0; i < s->arg_count; i++) {
                    out->args[i] = lower_expr(L, s->args[i]);
                    if (!out->args[i]) return -1;
                    out->arg_count++;
                }
            }
            return 0;
        }
        case AST_ST_ARRAY_STORE: {
            /* 数组性与元素类型已由 sema 核定，s->type 为元素类型 */
            int slot = locals_find(&L->method->locals, s->name);
            if (slot < 0) {
                fail_at(L, s->line, s->col, "internal error: unresolved name");
                return -1;
            }
            int idx = slot - L->method->locals.base;
            IrType arr_type = (idx >= 0 && idx < L->method->locals.count)
                                  ? L->method->locals.types[idx]
                                  : TY_INT;
            IrExpr *arr = new_ir(EX_LOCAL);
            if (!arr) { fail_at(L, s->line, s->col, "out of memory"); return -1; }
            arr->u.slot = slot;
            arr->local_type = arr_type;

            IrExpr *index = lower_expr(L, s->index);
            if (!index) return -1;
            IrExpr *index2 = NULL;
            if (s->index2) {
                index2 = lower_expr(L, s->index2);
                if (!index2) return -1;
            }
            IrExpr *index3 = NULL;
            if (s->index3) {
                index3 = lower_expr(L, s->index3);
                if (!index3) return -1;
            }
            IrExpr *value = lower_expr(L, s->expr);
            if (!value) return -1;

            out->kind = ST_ARRAY_STORE;
            out->slot = slot;
            out->type = map_type(s->type);
            out->array = arr;
            out->index = index;
            out->index2 = index2;
            out->index3 = index3;
            out->expr = value;
            return 0;
        }
    case AST_ST_YIELD: {
            if (L->cur_switch_slot < 0) {
                fail_at(L, s->line, s->col, "yield outside switch expression");
                return -1;
            }
            IrExpr *e = lower_expr(L, s->expr);
            if (!e) return -1;
            out->kind = ST_YIELD;
            out->slot = L->cur_switch_slot;
            out->type = map_type(s->expr->ty);
            out->expr = e;
            return 0;
        }
        case AST_ST_FOREACH:
            return lower_foreach(L, s, out);
        case AST_ST_LOCAL_CLASS:
            out->kind = ST_BLOCK;
            out->slot = -1;
            out->compound_op = -1;
            out->compound_type = TY_VOID;
            out->line = s->line;
            out->col = s->col;
            return 0;
    }
    fail_at(L, s->line, s->col, "unsupported statement");
    return -1;
}

static int lower_block(Lower *L, const AstBlock *in, IrBlock *out, int push_scope) {
    out->items = NULL;
    out->count = 0;
    if (push_scope) {
        int mark = L->method->locals.count;
        if (scope_push(L, mark) != 0) {
            fail_at(L, 1, 1, "out of memory");
            return -1;
        }
    }

    int cap = 0;
    for (int i = 0; i < in->count && !L->failed; i++) {
        IrStmt s;
        if (lower_stmt(L, &in->items[i], &s) != 0) {
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "LOWER_STMT_FAIL kind=%d line=%d col=%d failed=%d\n",
                        (int)in->items[i].kind, in->items[i].line,
                        in->items[i].col, L->failed);
            if (push_scope) scope_pop(L);
            return -1;
        }
        if (out->count >= cap) {
            cap = cap ? cap * 2 : 8;
            IrStmt *tmp = realloc(out->items, (size_t)cap * sizeof(IrStmt));
            if (!tmp) {
                fail_at(L, in->items[i].line, in->items[i].col, "out of memory");
                if (push_scope) scope_pop(L);
                return -1;
            }
            out->items = tmp;
        }
        out->items[out->count++] = s;
    }

    if (push_scope) scope_pop(L);
    return L->failed ? -1 : 0;
}

static int block_insert_at(IrBlock *b, int at, const IrStmt *items, int count) {
    if (count <= 0) return 0;
    IrStmt *tmp = realloc(b->items, (size_t)(b->count + count) * sizeof(IrStmt));
    if (!tmp) return -1;
    b->items = tmp;
    if (at < b->count) {
        memmove(&b->items[at + count], &b->items[at],
                (size_t)(b->count - at) * sizeof(IrStmt));
    }
    memcpy(&b->items[at], items, (size_t)count * sizeof(IrStmt));
    b->count += count;
    return 0;
}

/* 实例字段的初值属于构造器：JLS 12.5 规定 super() 返回之后、构造器体
   继续执行之前把它们按声明顺序写入。javac 也是这样把同一段代码复制进
   每个构造器（含 this(...) 转发链里被调用的那个）。 */
static int lower_field_inits_into(Lower *L, const AstClass *cl, IrBlock *body,
                                  int at, int line, int col) {
    int cap = 0;
    for (int i = 0; i < cl->field_count; i++) {
        if (cl->fields[i].init && !cl->fields[i].is_static) cap++;
    }
    for (int b = 0; b < cl->instance_block_count; b++)
        cap += cl->instance_blocks[b].block.count;
    if (cap == 0) return 0;
    IrStmt *items = calloc((size_t)cap, sizeof(IrStmt));
    if (!items) {
        fail_at(L, line, col, "out of memory");
        return -1;
    }
    int k = 0;
    int failed = 0;
    for (int i = 0; i <= cl->field_count && !failed; i++) {
        for (int b = 0; b < cl->instance_block_count && !failed; b++) {
            if (cl->instance_blocks[b].before_field != i) continue;
            AstBlock blk = cl->instance_blocks[b].block;
            IrBlock ib;
            memset(&ib, 0, sizeof(ib));
            if (lower_block(L, &blk, &ib, 1) != 0) {
                failed = 1;
                break;
            }
            if (ib.count > 0) {
                if (k + ib.count > cap) {
                    int ncap = k + ib.count + 8;
                    IrStmt *ni = realloc(items, (size_t)ncap * sizeof(IrStmt));
                    if (!ni) {
                        free(ib.items);
                        failed = 1;
                        break;
                    }
                    items = ni;
                    cap = ncap;
                }
                memcpy(&items[k], ib.items, (size_t)ib.count * sizeof(IrStmt));
                k += ib.count;
            }
            free(ib.items);
        }
        if (failed || i == cl->field_count) break;
        const AstField *f = &cl->fields[i];
        if (!f->init || f->is_static) continue;
        IrExpr *obj = this_local_expr(L, f->line, f->col);
        IrExpr *e = lower_expr(L, f->init);
        if (!obj || !e) {
            failed = 1;
            break;
        }
        items[k].kind = ST_FIELD_STORE;
        items[k].object = obj;
        items[k].field_name = dup_text(f->name);
        items[k].type = map_type(f->type);
        items[k].field_desc = dup_desc(f->type);
        items[k].expr = e;
        items[k].line = f->line;
        items[k].col = f->col;
        if (!items[k].field_name) {
            failed = 1;
            break;
        }
        k++;
    }
    if (failed) {
        free(items);
        fail_at(L, line, col, "out of memory");
        return -1;
    }
    if (block_insert_at(body, at, items, k) != 0) {
        free(items);
        fail_at(L, line, col, "out of memory");
        return -1;
    }
    free(items);
    return 0;
}

/* throws 子句写类型变量时，Exceptions 属性应使用其擦除上界。 */
static const char *throws_erasure_name(const AstMethod *am, const char *tn,
                                       char *buf, size_t buf_sz) {
    if (!am || !am->type_params || !tn) return tn;
    const char *p = strchr(am->type_params, '<');
    if (!p) return tn;
    p++;
    while (*p && *p != '>') {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p || *p == '>') break;
        char name[64];
        int nl = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '>' &&
               *p != '<' && *p != '&') {
            if (nl < 63) name[nl++] = *p;
            p++;
        }
        name[nl] = 0;
        char bound[256];
        strcpy(bound, "java/lang/Throwable");
        const char *save = p;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "extends", 7) == 0 &&
            (p[7] == ' ' || p[7] == '\t' || p[7] == '<')) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            int bl = 0;
            while (*p && *p != '&' && *p != ',' && *p != '>' &&
                   *p != ' ' && *p != '\t') {
                if (bl < 255) bound[bl++] = *p;
                p++;
            }
            bound[bl] = 0;
        } else {
            p = save;
        }
        if (strcmp(name, tn) == 0) {
            snprintf(buf, buf_sz, "%s", bound);
            return buf;
        }
        int depth = 0;
        while (*p && *p != '>') {
            if (*p == '<') depth++;
            else if (*p == '>') {
                if (depth == 0) break;
                depth--;
            } else if (*p == ',' && depth == 0) break;
            p++;
        }
        if (*p == ',') p++;
    }
    return tn;
}

static int lower_method(Lower *L, const AstClass *cl, const AstMethod *am, IrMethod *m) {
    memset(m, 0, sizeof(*m));
    m->name = dup_text(am->name);
    if (!m->name) {
        fail_at(L, am->line, am->col, "out of memory");
        return -1;
    }
    m->line = am->line;
    m->col = am->col;
    m->return_type = map_type(am->return_type);
    m->is_static = am->is_static;
    m->is_abstract = am->is_abstract;
    m->is_native = am->is_native;
    m->is_synchronized = am->is_synchronized;
    m->is_varargs = am->is_varargs;
    m->is_bridge = am->is_bridge;
    m->access = am->access;
    m->desc = build_method_desc(am);
    if (!m->desc) {
        fail_at(L, am->line, am->col, "out of memory");
        return -1;
    }
    if (am->throws_count > 0) {
        m->throws_names = calloc((size_t)am->throws_count, sizeof(char *));
        if (!m->throws_names) {
            fail_at(L, am->line, am->col, "out of memory");
            return -1;
        }
        for (int i = 0; i < am->throws_count; i++) {
            char ebuf[256];
            const char *tn = throws_erasure_name(am, am->throws_names[i],
                                                 ebuf, sizeof(ebuf));
            m->throws_names[m->throws_count] = tn ? dup_text(tn) : NULL;
            if (tn && !m->throws_names[m->throws_count]) {
                fail_at(L, am->line, am->col, "out of memory");
                return -1;
            }
            m->throws_count++;
        }
    }
    /* 抽象方法与 native 方法都没有方法体：不建 locals，但参数信息
       （MethodParameters 与 RuntimeVisibleParameterAnnotations）仍须保留。 */
    if (am->param_count > 0) {
        m->params = calloc((size_t)am->param_count, sizeof(IrParam));
        if (!m->params) {
            fail_at(L, am->line, am->col, "out of memory");
            return -1;
        }
        for (int i = 0; i < am->param_count; i++) {
            m->params[i].name = dup_text(am->params[i].name);
            if (!m->params[i].name) {
                fail_at(L, am->line, am->col, "out of memory");
                return -1;
            }
            m->params[i].type = map_type(am->params[i].type);
            m->params[i].type_cls = dup_type_cls(am->params[i].type);
            m->param_count++;
        }
    }
    if (am->is_abstract || am->is_native) return 0;

    m->locals.base = 0;
    int local_slots = am->is_static ? 0 : 1;
    for (int i = 0; i < m->param_count; i++) {
        local_slots += ir_type_slots(m->params[i].type);
    }
    m->locals.count = local_slots;
    m->locals.max_count = local_slots;
    m->locals.cap = local_slots > 0 ? local_slots : 1;
    m->locals.names = calloc((size_t)m->locals.cap, sizeof(char *));
    m->locals.types = calloc((size_t)m->locals.cap, sizeof(IrType));
    m->locals.type_cls = calloc((size_t)m->locals.cap, sizeof(char *));
    if (!m->locals.names || !m->locals.types || !m->locals.type_cls) {
        fail_at(L, am->line, am->col, "out of memory");
        return -1;
    }
    int slot = 0;
    if (!am->is_static) {
        m->locals.names[slot] = dup_text("this");
        if (!m->locals.names[slot]) {
            fail_at(L, am->line, am->col, "out of memory");
            return -1;
        }
        m->locals.types[slot++] = TY_OBJECT;
    }
    for (int i = 0; i < m->param_count; i++) {
        m->locals.names[slot] = dup_text(m->params[i].name);
        if (!m->locals.names[slot]) {
            fail_at(L, am->line, am->col, "out of memory");
            return -1;
        }
        m->locals.types[slot] = m->params[i].type;
        m->locals.type_cls[slot] =
            m->params[i].type_cls ? dup_text(m->params[i].type_cls) : NULL;
        slot++;
        if (ir_type_slots(m->params[i].type) == 2) {
            m->locals.names[slot] = NULL;
            m->locals.types[slot] = TY_VOID;
            m->locals.type_cls[slot] = NULL;
            slot++;
        }
    }

    L->method = m;
    L->mark_count = 0;

    /* 预留给 return 穿过 TWR 时暂存返回值；必须在方法体降糖前分配，
       否则会与已经出作用域的资源槽/局部槽复用同一 slot。 */
    int sc = locals_add_cls(L, "$retTmp", TY_LONG, NULL, am->line, am->col);
    if (sc < 0) return -1;
    m->scratch_slot = sc;

    IrBlock body = {0};
    if (lower_block(L, &am->body, &body, 1) != 0) {
        free(body.items);
        return -1;
    }
    /* 构造器：字段初值插在构造器调用之后。
       JLS 12.5：走 this(...) 转发的构造器自己不跑实例初始化代码——那段代码在
       被转发的那个构造器里执行，否则会重复初始化（javac 同样跳过）。 */
    if (am->is_ctor) {
        int has_ctor_call = body.count > 0 && body.items[0].kind == ST_CTOR_CALL;
        int delegates_to_this = has_ctor_call && body.items[0].ctor_owner &&
                                strcmp(body.items[0].ctor_owner, cl->name) == 0;
        if (!delegates_to_this) {
            int at = has_ctor_call ? 1 : 0;
            /* 局部类捕获字段的写回必须在实例字段初始化式之前完成。 */
            while (at < body.count && body.items[at].kind == ST_FIELD_STORE &&
                   body.items[at].field_name) {
                int is_cap = 0;
                for (int c = 0; c < cl->capture_count; c++) {
                    if (cl->capture_names[c] &&
                        strcmp(cl->capture_names[c], body.items[at].field_name) == 0) {
                        is_cap = 1;
                        break;
                    }
                }
                if (!is_cap) break;
                at++;
            }
            if (lower_field_inits_into(L, cl, &body, at, am->line, am->col) != 0) {
                free(body.items);
                return -1;
            }
        }
    }
    m->stmts = body.items;
    m->stmt_count = body.count;
    return 0;
}

static int lower_type_decls(const AstProgram *prog, IrProgram *out) {
    if (!prog || prog->class_count <= 0) return 0;

    out->type_decls = calloc((size_t)prog->class_count, sizeof(*out->type_decls));
    if (!out->type_decls) return -1;
    out->type_decl_count = prog->class_count;

    for (int i = 0; i < prog->class_count; i++) {
        const AstClass *src = &prog->classes[i];
        IrTypeDecl *dst = &out->type_decls[i];
        dst->name = dup_text(src->name);
        dst->super_name = src->super_name ? dup_text(src->super_name) : NULL;
        dst->is_interface = src->is_interface;
        dst->is_public = src->is_public || src->nested_public;
        dst->is_final = src->is_final || src->is_record;
        dst->is_abstract = src->is_abstract;
        dst->is_enum = src->is_enum;
        dst->is_annotation = src->is_annotation;
        dst->is_static_nested = src->is_static_nested || src->is_interface ||
                                src->is_enum || src->is_annotation ||
                                src->is_record;
        if (!dst->name || (src->super_name && !dst->super_name)) return -1;

        if (src->iface_count > 0) {
            dst->ifaces = calloc((size_t)src->iface_count, sizeof(*dst->ifaces));
            if (!dst->ifaces) return -1;
            for (int j = 0; j < src->iface_count; j++) {
                dst->ifaces[j] = dup_text(src->ifaces[j]);
                if (!dst->ifaces[j]) return -1;
                dst->iface_count++;
            }
        }
    }
    return 0;
}

/* ===== 共享类型表（javac Symtab 的对应物之一） =====
   模块批编译时每个类的 IrProgram 都要带上「同源文件全部类型」供 StackMap
   层次合并。过去是每类一份全量深拷贝（n 类 → O(n²) 字符串与结构复制）；
   现在整个编译构建一次共享表，各 IrProgram 借用同一份数据
   （IrProgram.type_decls_borrowed = 1，ir_free 跳过释放）。 */

static IrTypeDecl *g_shared_type_decls;
static int g_shared_type_decl_count;

void lower_set_shared_type_table(IrTypeDecl *table, int count) {
    g_shared_type_decls = table;
    g_shared_type_decl_count = count;
}

IrTypeDecl *lower_build_type_table(const AstProgram *prog, int *out_count) {
    if (out_count) *out_count = 0;
    if (!prog || prog->class_count <= 0) return NULL;
    IrTypeDecl *table = calloc((size_t)prog->class_count, sizeof(*table));
    if (!table) return NULL;
    for (int i = 0; i < prog->class_count; i++) {
        const AstClass *src = &prog->classes[i];
        IrTypeDecl *dst = &table[i];
        dst->name = dup_text(src->name);
        dst->super_name = src->super_name ? dup_text(src->super_name) : NULL;
        dst->is_interface = src->is_interface;
        dst->is_public = src->is_public || src->nested_public;
        dst->is_final = src->is_final || src->is_record;
        dst->is_abstract = src->is_abstract;
        dst->is_enum = src->is_enum;
        dst->is_annotation = src->is_annotation;
        dst->is_static_nested = src->is_static_nested || src->is_interface ||
                                src->is_enum || src->is_annotation ||
                                src->is_record;
        if (!dst->name || (src->super_name && !dst->super_name)) {
            lower_type_table_free(table, prog->class_count);
            return NULL;
        }
        if (src->iface_count > 0) {
            dst->ifaces = calloc((size_t)src->iface_count, sizeof(*dst->ifaces));
            if (!dst->ifaces) {
                lower_type_table_free(table, prog->class_count);
                return NULL;
            }
            for (int j = 0; j < src->iface_count; j++) {
                dst->ifaces[j] = dup_text(src->ifaces[j]);
                if (!dst->ifaces[j]) {
                    dst->iface_count = (int)src->iface_count;
                    lower_type_table_free(table, prog->class_count);
                    return NULL;
                }
                dst->iface_count++;
            }
        }
    }
    if (out_count) *out_count = prog->class_count;
    return table;
}

void lower_type_table_free(IrTypeDecl *table, int count) {
    if (!table) return;
    for (int i = 0; i < count; i++) {
        free(table[i].name);
        free(table[i].super_name);
        for (int j = 0; j < table[i].iface_count; j++)
            free(table[i].ifaces[j]);
        free(table[i].ifaces);
    }
    free(table);
}

static IrAnnoValue *lower_anno_value(const AstAnnoValue *v);

static IrAnno *lower_one_anno(const AstAnno *a) {
    if (!a || a->visibility < 0) return NULL;
    IrAnno *out = calloc(1, sizeof(*out));
    if (!out) return NULL;
    size_t n = strlen(a->type_name ? a->type_name : "java/lang/Object");
    char *desc = malloc(n + 3);
    if (!desc) { free(out); return NULL; }
    snprintf(desc, n + 3, "L%s;", a->type_name ? a->type_name : "java/lang/Object");
    out->type_desc = desc;
    out->visibility = a->visibility;
    if (a->elem_count > 0) {
        out->elems = calloc((size_t)a->elem_count, sizeof(*out->elems));
        if (!out->elems) { free(desc); free(out); return NULL; }
        for (int i = 0; i < a->elem_count; i++) {
            IrAnnoValue *nv = lower_anno_value(a->elems[i].value);
            if (!nv) continue;
            out->elems[out->elem_count].name = dup_text(a->elems[i].name);
            out->elems[out->elem_count].value = nv;
            out->elem_count++;
        }
    }
    return out;
}

static IrAnnoValue *lower_anno_value(const AstAnnoValue *v) {
    if (!v) return NULL;
    IrAnnoValue *out = calloc(1, sizeof(*out));
    if (!out) return NULL;
    switch (v->kind) {
        case 1: out->tag = 'I'; out->i = (int32_t)v->i; break;
        case 2: out->tag = 'J'; out->l = (int64_t)v->i; break;
        case 3: out->tag = 'Z'; out->i = v->i ? 1 : 0; break;
        case 4: out->tag = 'C'; out->i = (int32_t)(v->i & 0xffff); break;
        case 5: out->tag = 'B'; out->i = (int32_t)(int8_t)v->i; break;
        case 6: out->tag = 'S'; out->i = (int32_t)(int16_t)v->i; break;
        case 7: out->tag = 'F'; out->f = (float)v->d; break;
        case 8: out->tag = 'D'; out->d = v->d; break;
        case 9: out->tag = 's'; out->str = dup_text(v->str ? v->str : ""); break;
        case 10: out->tag = 'c'; out->str = dup_text(v->str ? v->str : "java/lang/Object"); break;
        case 11:
            out->tag = 'e';
            out->str = dup_text(v->str ? v->str : "Ljava/lang/Object;");
            out->name = dup_text(v->name ? v->name : "");
            break;
        case 12:
            out->tag = '@';
            out->anno = lower_one_anno(v->anno);
            if (!out->anno) { free(out); return NULL; }
            break;
        case 13:
            out->tag = '[';
            if (v->item_count > 0) {
                out->items = calloc((size_t)v->item_count, sizeof(*out->items));
                if (!out->items) { free(out); return NULL; }
                for (int i = 0; i < v->item_count; i++) {
                    IrAnnoValue *it = lower_anno_value(v->items[i]);
                    if (it) out->items[out->item_count++] = it;
                }
            }
            break;
        default:
            free(out);
            return NULL;
    }
    return out;
}

static int lower_anno_list_ex(AstAnno **list, int count, IrAnno ***out_list,
                              int *out_count, int type_context) {
    *out_list = NULL;
    *out_count = 0;
    if (!list || count <= 0) return 0;
    IrAnno **arr = calloc((size_t)count, sizeof(*arr));
    if (!arr) return -1;
    for (int i = 0; i < count; i++) {
        AstAnno *a = list[i];
        if (!a) continue;
        if (type_context ? !a->type_use : !a->decl_use) continue;
        IrAnno *ia = lower_one_anno(a);
        if (ia) arr[(*out_count)++] = ia;
    }
    *out_list = arr;
    return 0;
}

static int lower_anno_list(AstAnno **list, int count, IrAnno ***out_list,
                           int *out_count) {
    return lower_anno_list_ex(list, count, out_list, out_count, 0);
}

static int lower_type_anno_list(AstAnno **list, int count, int target_type,
                                int target_index, IrTypeAnno **out_list,
                                int *out_count) {
    *out_list = NULL;
    *out_count = 0;
    if (!list || count <= 0) return 0;
    int n = 0;
    for (int i = 0; i < count; i++)
        if (list[i] && list[i]->visibility >= 0 && list[i]->type_use) n++;
    if (n == 0) return 0;
    IrTypeAnno *arr = calloc((size_t)n, sizeof(*arr));
    if (!arr) return -1;
    int at = 0;
    for (int i = 0; i < count; i++) {
        AstAnno *a = list[i];
        if (!a || a->visibility < 0 || !a->type_use) continue;
        IrAnno *ia = lower_one_anno(a);
        if (!ia) continue;
        arr[at].target_type = target_type;
        arr[at].target_index = target_index;
        arr[at].anno = ia;
        int plen = a->type_path_set ? a->type_path_len : 0;
        if (plen > (int)sizeof(arr[at].type_path)) plen = (int)sizeof(arr[at].type_path);
        if (plen > 0) memcpy(arr[at].type_path, a->type_path, (size_t)plen);
        arr[at].type_path_len = plen;
        at++;
    }
    *out_list = arr;
    *out_count = at;
    return 0;
}

/* 求值 String 编译期常量（当前模块内）：字符串字面量及 '+' 拼接，
   以及同模块内 static final String 常量引用。跨模块常量由对方
   class 的 ConstantValue 属性提供。 */
/* String 与 java.lang.String 都是字符串类型；后者解析为 OBJECT。 */
static int ast_field_is_string(AstTypeRef t) {
    if (t.kind == AST_TY_STRING) return 1;
    return t.kind == AST_TY_OBJECT && t.cls &&
           (strcmp(t.cls, "java/lang/String") == 0 || strcmp(t.cls, "String") == 0);
}

static char *lower_const_string_expr(const AstProgram *prog,
                                     const AstClass *cls,
                                     const AstExpr *e, int depth) {
    if (!e || depth > 16) return NULL;
    if (e->kind == AST_EX_STRING)
        return e->u.string ? dup_text(e->u.string) : NULL;
    if (e->kind == AST_EX_NAME &&
        e->u.name.is_field == 1 && e->u.name.name) {
        const char *owner = e->u.name.owner;
        if (!owner && cls) owner = cls->name;
        const AstClass *oc = owner ? ast_find_class(prog, owner) : cls;
        if (oc) {
            for (int i = 0; i < oc->field_count; i++) {
                const AstField *f = &oc->fields[i];
                if (f->name && strcmp(f->name, e->u.name.name) == 0 &&
                    f->is_static && f->is_final &&
                    ast_field_is_string(f->type) && f->init)
                    return lower_const_string_expr(prog, oc, f->init, depth + 1);
            }
        }
        return NULL;
    }
    if (e->kind == AST_EX_FIELD && e->u.field.is_static &&
        e->u.field.name) {
        const char *owner = e->u.field.decl_owner;
        if (!owner && e->u.field.object &&
            e->u.field.object->kind == AST_EX_NAME)
            owner = e->u.field.object->u.name.name;
        const AstClass *oc = owner ? ast_find_class(prog, owner) : NULL;
        if (oc) {
            for (int i = 0; i < oc->field_count; i++) {
                const AstField *f = &oc->fields[i];
                if (f->name && strcmp(f->name, e->u.field.name) == 0 &&
                    f->is_static && f->is_final &&
                    ast_field_is_string(f->type) && f->init)
                    return lower_const_string_expr(prog, oc, f->init, depth + 1);
            }
        }
        return NULL;
    }
    if (e->kind == AST_EX_BIN && e->u.bin.op == AST_OP_ADD) {
        char *l = lower_const_string_expr(prog, cls, e->u.bin.lhs, depth + 1);
        char *r = lower_const_string_expr(prog, cls, e->u.bin.rhs, depth + 1);
        if (!l || !r) { free(l); free(r); return NULL; }
        size_t ln = strlen(l), rn = strlen(r);
        char *s = malloc(ln + rn + 1);
        if (!s) { free(l); free(r); return NULL; }
        memcpy(s, l, ln);
        memcpy(s + ln, r, rn + 1);
        free(l); free(r);
        return s;
    }
    return NULL;
}

int lower_program(const AstProgram *prog, const AstClass *ast, IrProgram *out) {
    memset(out, 0, sizeof(*out));
    if (!ast) return -1;

    Lower L;
    memset(&L, 0, sizeof(L));
    L.src_name = (ast && ast->src_name && ast->src_name[0])
                     ? ast->src_name
                     : ((prog && prog->src_name) ? prog->src_name : "<input>");

    out->src_name = L.src_name;
    out->class_name = dup_text(ast->name);
    out->super_name = ast->super_name ? dup_text(ast->super_name) : NULL;
    out->is_public = ast->is_public || ast->nested_public;
    out->is_final = ast->is_final || ast->is_record;
    out->is_interface = ast->is_interface;
    /* 接口天然是抽象的（JVMS 4.1：ACC_INTERFACE 必须同时带 ACC_ABSTRACT） */
    out->is_abstract = ast->is_interface || ast->is_abstract;
    out->is_enum = ast->is_enum;
    out->is_annotation = ast->is_annotation;
    out->is_record = ast->is_record;
    out->is_sealed = ast->is_sealed;
    if (ast->generic_sig) out->signature = dup_text(ast->generic_sig);
    if (ast->is_record && ast->record_param_count > 0) {
        out->record_components = calloc((size_t)ast->record_param_count,
                                        sizeof(*out->record_components));
        if (!out->record_components) return -1;
        for (int i = 0; i < ast->record_param_count; i++) {
            IrRecordComponent *rc = &out->record_components[i];
            rc->name = dup_text(ast->record_params[i].name);
            rc->desc = dup_desc(ast->record_params[i].type);
            if (ast->record_params[i].type.sig)
                rc->signature = dup_text(ast->record_params[i].type.sig);
            lower_anno_list(ast->record_params[i].anno_list,
                            ast->record_params[i].anno_count,
                            &rc->annos, &rc->anno_count);
            if (!rc->name || !rc->desc) return -1;
            out->record_component_count++;
        }
    }
    if (ast->permit_count > 0) {
        out->permit_names = calloc((size_t)ast->permit_count, sizeof(char *));
        if (!out->permit_names) return -1;
        for (int i = 0; i < ast->permit_count; i++)
            out->permit_names[out->permit_count++] =
                dup_text(ast->permit_names[i]);
    }
    lower_anno_list(ast->anno_list, ast->anno_count, &out->annos,
                    &out->anno_count);
    if (ast->outer_name && ast->enclosing_method) {
        out->enclosing_class = dup_text(ast->outer_name);
        out->enclosing_method = dup_text(ast->enclosing_method);
        out->enclosing_desc = ast->enclosing_desc
                                  ? dup_text(ast->enclosing_desc)
                                  : dup_text("()V");
        if (!out->enclosing_class || !out->enclosing_method ||
            !out->enclosing_desc)
            return -1;
    }
    if (!out->class_name || (ast->super_name && !out->super_name)) return -1;
    if (ast->iface_count > 0) {
        out->ifaces = calloc((size_t)ast->iface_count, sizeof(*out->ifaces));
        if (!out->ifaces) return -1;
        for (int i = 0; i < ast->iface_count; i++) {
            out->ifaces[i] = dup_text(ast->ifaces[i]);
            if (!out->ifaces[i]) {
                out->iface_count = i;
                return -1;
            }
            out->iface_count++;
        }
    }

    /* 类型声明表：模块批编译走共享表（借用，O(1)）；单文件/未设置共享表
       时按原样为本程序构建一份（自有，ir_free 释放）。 */
    if (g_shared_type_decls || g_shared_type_decl_count > 0) {
        out->type_decls = g_shared_type_decls;
        out->type_decl_count = g_shared_type_decl_count;
        out->type_decls_borrowed = 1;
    } else if (lower_type_decls(prog, out) != 0) {
        return -1;
    }

    if (ast->field_count > 0) {
        out->fields = calloc((size_t)ast->field_count, sizeof(IrField));
        if (!out->fields) {
            free(out->class_name);
            out->class_name = NULL;
            return -1;
        }
        for (int i = 0; i < ast->field_count; i++) {
            out->fields[i].name = dup_text(ast->fields[i].name);
            out->fields[i].type = map_type(ast->fields[i].type);
            out->fields[i].desc = dup_desc(ast->fields[i].type);
            if (ast->fields[i].type.sig)
                out->fields[i].signature = dup_text(ast->fields[i].type.sig);
            out->fields[i].is_static = ast->fields[i].is_static;
            out->fields[i].is_final = ast->fields[i].is_final;
            out->fields[i].is_enum_constant = ast->fields[i].is_enum_constant;
            out->fields[i].access = ast->fields[i].access;
            if (ast->fields[i].is_static && ast->fields[i].is_final &&
                ast_field_is_string(ast->fields[i].type) &&
                ast->fields[i].init)
                out->fields[i].const_str =
                    lower_const_string_expr(prog, ast, ast->fields[i].init, 0);
            lower_anno_list(ast->fields[i].anno_list,
                            ast->fields[i].anno_count,
                            &out->fields[i].annos, &out->fields[i].anno_count);
            lower_type_anno_list(ast->fields[i].anno_list,
                                 ast->fields[i].anno_count, 0x13, -1,
                                 &out->fields[i].type_annos,
                                 &out->fields[i].type_anno_count);
            if (!out->fields[i].name) {
                out->field_count = i;
                free(L.marks);
                return -1;
            }
            out->field_count++;
        }
    }

    /* 有初值的 static 字段 → 合成 <clinit>；构造器由 sema 保证一定存在
       （没有显式构造器时它会补一个默认的），字段初值由 lower_method 插进去 */
    int clinit_field_count = 0;
    for (int i = 0; i < ast->field_count; i++) {
        if (ast->fields[i].init && ast->fields[i].is_static) clinit_field_count++;
    }
    int clinit_needed = clinit_field_count > 0 || ast->static_block_count > 0;
    int extra_methods = clinit_needed ? 1 : 0;
    /* lambda 体会追加 private static 合成方法；一次编译单元里最多 256 个 */
    int method_cap = ast->method_count + extra_methods + 256;
    if (method_cap > 0) {
        out->methods = calloc((size_t)method_cap, sizeof(IrMethod));
        if (!out->methods) {
            free(L.marks);
            return -1;
        }
    }
    L.program = out;
    L.method_cap = method_cap;
    L.lambda_counter = 0;

    if (clinit_needed) {
        IrMethod *cm = &out->methods[out->method_count++];
        memset(cm, 0, sizeof(*cm));
        cm->name = dup_text("<clinit>");
        cm->desc = dup_text("()V");
        cm->return_type = TY_VOID;
        cm->is_static = 1;
        if (!cm->name || !cm->desc) {
            free(L.marks);
            return -1;
        }
        L.method = cm;
        /* 静态字段初值与 static { ... } 按源码出现顺序执行。 */
        int cap = clinit_field_count + 8;
        for (int b = 0; b < ast->static_block_count; b++)
            cap += ast->static_blocks[b].block.count;
        IrStmt *stmts = cap > 0 ? calloc((size_t)cap, sizeof(IrStmt)) : NULL;
        if (cap > 0 && !stmts) {
            free(L.marks);
            return -1;
        }
        int nstmt = 0;
        int emit_failed = 0;
        for (int i = 0; i <= ast->field_count && !emit_failed; i++) {
            for (int b = 0; b < ast->static_block_count && !emit_failed; b++) {
                if (ast->static_blocks[b].before_field != i) continue;
                AstBlock blk = ast->static_blocks[b].block;
                IrBlock ib;
                memset(&ib, 0, sizeof(ib));
                if (lower_block(&L, &blk, &ib, 1) != 0) {
                    emit_failed = 1;
                    break;
                }
                if (ib.count > 0) {
                    if (nstmt + ib.count > cap) {
                        int ncap = nstmt + ib.count + 8;
                        IrStmt *ns = realloc(stmts, (size_t)ncap * sizeof(IrStmt));
                        if (!ns) {
                            free(ib.items);
                            emit_failed = 1;
                            break;
                        }
                        stmts = ns;
                        cap = ncap;
                    }
                    memcpy(&stmts[nstmt], ib.items,
                           (size_t)ib.count * sizeof(IrStmt));
                    nstmt += ib.count;
                }
                free(ib.items);
            }
            if (emit_failed || i == ast->field_count) break;
            const AstField *f = &ast->fields[i];
            if (!f->init || !f->is_static) continue;
            IrExpr *e = lower_expr(&L, f->init);
            if (!e) { emit_failed = 1; break; }
            if (nstmt >= cap) {
                int ncap = nstmt + 8;
                IrStmt *ns = realloc(stmts, (size_t)ncap * sizeof(IrStmt));
                if (!ns) { emit_failed = 1; break; }
                stmts = ns;
                cap = ncap;
            }
            memset(&stmts[nstmt], 0, sizeof(IrStmt));
            stmts[nstmt].kind = ST_STATIC_STORE;
            stmts[nstmt].field_name = dup_text(f->name);
            stmts[nstmt].type = map_type(f->type);
            stmts[nstmt].field_desc = dup_desc(f->type);
            stmts[nstmt].expr = e;
            stmts[nstmt].line = f->line;
            stmts[nstmt].col = f->col;
            if (!stmts[nstmt].field_name) { emit_failed = 1; break; }
            nstmt++;
        }
        if (emit_failed) {
            free(stmts);
            free(L.marks);
            return -1;
        }
        cm->stmts = stmts;
        cm->stmt_count = nstmt;
        /* void 方法末尾 0xb1 由 cf_write_program 追加 */
    }

    for (int i = 0; i < ast->method_count; i++) {
        /* 先占住槽位：lower_method 内部可能为 lambda 追加合成方法，
           不能让它们覆盖当前方法 */
        IrMethod *slot = &out->methods[out->method_count++];
        if (lower_method(&L, ast, &ast->methods[i], slot) != 0) {
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "LOWER_METHOD_FAIL %s line=%d failed=%d\n",
                        ast->methods[i].name ? ast->methods[i].name : "-",
                        ast->methods[i].line, L.failed);
            free(L.marks);
            return -1;
        }
        if (ast->methods[i].generic_sig)
            slot->signature = dup_text(ast->methods[i].generic_sig);
        lower_anno_list(ast->methods[i].anno_list,
                        ast->methods[i].anno_count,
                        &slot->annos, &slot->anno_count);
        lower_type_anno_list(ast->methods[i].anno_list,
                             ast->methods[i].anno_count, 0x14, -1,
                             &slot->type_annos, &slot->type_anno_count);
        if (ast->methods[i].default_value)
            slot->default_value = lower_anno_value(ast->methods[i].default_value);
        for (int k = 0; k < slot->param_count &&
                        k < ast->methods[i].param_count; k++) {
            lower_anno_list(ast->methods[i].params[k].anno_list,
                            ast->methods[i].params[k].anno_count,
                            &slot->params[k].annos,
                            &slot->params[k].anno_count);
            IrTypeAnno *pa = NULL;
            int pn = 0;
            lower_type_anno_list(ast->methods[i].params[k].anno_list,
                                 ast->methods[i].params[k].anno_count,
                                 0x16, k, &pa, &pn);
            if (pn > 0) {
                IrTypeAnno *grown = realloc(slot->type_annos,
                    (size_t)(slot->type_anno_count + pn) * sizeof(*grown));
                if (grown) {
                    slot->type_annos = grown;
                    memcpy(slot->type_annos + slot->type_anno_count, pa,
                           (size_t)pn * sizeof(*pa));
                    slot->type_anno_count += pn;
                    free(pa);
                } else {
                    free(pa);
                }
            }
        }
    }

    free(L.marks);
    return L.failed ? -1 : 0;
}
