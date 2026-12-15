#include "names.h"
#include "loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 名称解析：把源码里的简单类名解析成二进制名。
   这是 JLS 6.5.5「类型名的意义」的教学子集——只做单类型导入之外的三种候选：
   本编译单元声明、同包、隐式 java.lang（再加默认包兼容既有用例）。 */

typedef struct {
    AstProgram *prog;
    const char *pkg;       /* 单元包（"a/b"）；"" 表示默认包 */
    const char *cp;        /* 类路径 */
    char boot[512];        /* 引导类根：CSG_BOOTSTRAP，回退 build/rt/bootstrap */
    char **decl;           /* 本单元声明的简单类名 */
    int decl_count;
} Names;

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (!p) return NULL;
    memcpy(p, s, n);
    return p;
}

static int has_slash(const char *s) { return s && strchr(s, '/') != NULL; }

/* 用新名字替换 *slot（旧名字归 AST 所有，唯一引用） */
static int replace_name(Names *n, char **slot, char *new_name) {
    (void)n;
    if (!slot || !new_name) return 0;
    if (*slot && strcmp(*slot, new_name) == 0) {
        free(new_name);
        return 0;
    }
    free(*slot);
    *slot = new_name;
    return 0;
}

static int file_exists(const char *classpath, const char *binary_name) {
    char path[1024];
    return cl_find_class_file(classpath, binary_name, path, sizeof(path)) == 0;
}

static int is_declared(const Names *n, const char *name) {
    for (int i = 0; i < n->decl_count; i++) {
        if (strcmp(n->decl[i], name) == 0) return 1;
    }
    return 0;
}

static char *with_pkg(const Names *n, const char *name) {
    if (!n->pkg || !n->pkg[0]) return dup_text(name);
    char buf[512];
    snprintf(buf, sizeof(buf), "%s/%s", n->pkg, name);
    return dup_text(buf);
}

/* 简单名 → 二进制名；命中返回新分配的字符串，未命中返回 NULL（保留原名）。 */
static char *resolve_simple(Names *n, const char *name) {
    if (!name || !name[0]) return NULL;
    if (has_slash(name)) return NULL;         /* 已是二进制名 */
    if (name[0] == '[') return NULL;           /* 数组描述符，另由 resolve_desc 处理 */
    if (is_declared(n, name)) return with_pkg(n, name);
    if (n->pkg && n->pkg[0]) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s/%s", n->pkg, name);
        if (file_exists(n->cp, buf)) return dup_text(buf);
    }
    char jl[512];
    snprintf(jl, sizeof(jl), "java/lang/%s", name);
    if (file_exists(n->boot, jl) || file_exists(n->cp, jl)) return dup_text(jl);
    if (file_exists(n->cp, name)) return dup_text(name);
    return NULL;
}

/* 数组/引用描述符里的类名（"[LException;" → "[Ljava/lang/Exception;"）。
   描述符可以嵌多层 "[["。 */
static char *resolve_desc(Names *n, const char *s) {
    if (!s || s[0] != '[') return NULL;
    const char *l = NULL;
    for (const char *q = s; *q; q++) {
        if (*q == 'L') { l = q; break; }
        if (*q != '[') return NULL;            /* 基本类型数组，无类名 */
    }
    if (!l) return NULL;
    const char *semi = strchr(l, ';');
    if (!semi || semi[1] != 0) return NULL;
    size_t clen = (size_t)(semi - (l + 1));
    if (clen == 0 || clen >= 256) return NULL;
    char cls[256];
    memcpy(cls, l + 1, clen);
    cls[clen] = 0;
    char *bin = resolve_simple(n, cls);
    if (!bin) return NULL;
    size_t pre = (size_t)(l - s);
    char buf[512];
    if (pre + strlen(bin) + 3 >= sizeof(buf)) {
        free(bin);
        return NULL;
    }
    memcpy(buf, s, pre);
    snprintf(buf + pre, sizeof(buf) - pre, "L%s;", bin);
    free(bin);
    return dup_text(buf);
}

static char *resolve_any(Names *n, const char *name) {
    if (!name || !name[0]) return NULL;
    if (name[0] == '[') return resolve_desc(n, name);
    /* 点分全限定名（`java.io.PrintStream`）：直接归一成二进制名再探测。
       rt 下的类没有 import，只能用全名引用彼此。 */
    if (strchr(name, '.')) {
        char buf[512];
        size_t k = 0;
        for (const char *q = name; *q && k + 1 < sizeof(buf); q++) {
            buf[k++] = (*q == '.') ? '/' : *q;
        }
        buf[k] = 0;
        if (file_exists(n->boot, buf) || file_exists(n->cp, buf)) return dup_text(buf);
        return NULL;
    }
    return resolve_simple(n, name);
}

static void resolve_slot(Names *n, char **slot) {
    if (!slot || !*slot) return;
    char *bin = resolve_any(n, *slot);
    if (bin) replace_name(n, slot, bin);
}

/* cls 字段同时承载「类名」和「数组描述符」，交给 resolve_any 分派。
   注意：AstTypeRef.cls 是「借用」语义——它可能直接指向类声明的名字或词法记号文本，
   所以这里只换成新的二进制名，不释放旧串（旧串归其所有者管理）。 */
static void walk_type(Names *n, AstTypeRef *t) {
    if (!t || !t->cls) return;
    char *bin = resolve_any(n, t->cls);
    if (!bin) return;
    if (strcmp(t->cls, bin) == 0) {
        free(bin);
        return;
    }
    t->cls = bin;
}

static void walk_expr(Names *n, AstExpr *e);
static void walk_block(Names *n, AstBlock *b);
static void walk_stmt(Names *n, AstStmt *s);

static void walk_args(Names *n, AstExpr **args, int count) {
    for (int i = 0; i < count; i++) walk_expr(n, args[i]);
}

static void walk_expr(Names *n, AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EX_BIN:
            walk_expr(n, e->u.bin.lhs);
            walk_expr(n, e->u.bin.rhs);
            break;
        case AST_EX_CMP:
            walk_expr(n, e->u.cmp.lhs);
            walk_expr(n, e->u.cmp.rhs);
            break;
        case AST_EX_LOGIC:
            walk_expr(n, e->u.logic.lhs);
            walk_expr(n, e->u.logic.rhs);
            break;
        case AST_EX_COND:
            walk_expr(n, e->u.cond.cond);
            walk_expr(n, e->u.cond.then_expr);
            walk_expr(n, e->u.cond.else_expr);
            break;
        case AST_EX_INCDEC:
            walk_expr(n, e->u.incdec.operand);
            break;
        case AST_EX_NEG:
        case AST_EX_BITNOT:
        case AST_EX_NOT:
        case AST_EX_ARRAY_LENGTH:
            walk_expr(n, e->u.operand);
            break;
        case AST_EX_CALL:
            /* owner 是「Type.m()」里的类型限定名；NULL 表示无 */
            if (e->u.call.owner) resolve_slot(n, &e->u.call.owner);
            walk_expr(n, e->u.call.receiver);
            walk_args(n, e->u.call.args, e->u.call.arg_count);
            walk_type(n, &e->u.call.varargs_elem);
            break;
        case AST_EX_FIELD:
            /* Type.FIELD：静态字段访问时 object 其实是个类型名 */
            if (e->u.field.object && e->u.field.object->kind == AST_EX_NAME &&
                e->u.field.object->u.name.name) {
                char *bin = resolve_any(n, e->u.field.object->u.name.name);
                if (bin) replace_name(n, &e->u.field.object->u.name.name, bin);
            } else {
                walk_expr(n, e->u.field.object);
            }
            break;
        case AST_EX_NEW_OBJECT:
            if (e->u.new_object.cls) resolve_slot(n, &e->u.new_object.cls);
            walk_args(n, e->u.new_object.args, e->u.new_object.arg_count);
            break;
        case AST_EX_NEW_ARRAY:
            walk_type(n, &e->u.new_array.elem_type);
            walk_expr(n, e->u.new_array.size);
            walk_expr(n, e->u.new_array.size2);
            walk_expr(n, e->u.new_array.size3);
            break;
        case AST_EX_ARRAY_LOAD:
            walk_expr(n, e->u.at.array);
            walk_expr(n, e->u.at.index);
            break;
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST:
            walk_expr(n, e->u.typeop.operand);
            if (e->u.typeop.type_name) resolve_slot(n, &e->u.typeop.type_name);
            break;
        case AST_EX_CLASS_LIT:
            if (e->u.class_lit.binary_name) {
                resolve_slot(n, &e->u.class_lit.binary_name);
            }
            break;
        case AST_EX_IFACE_SUPER:
            if (e->u.iface_super) resolve_slot(n, &e->u.iface_super);
            break;
        case AST_EX_LAMBDA:
            for (int i = 0; i < e->u.lambda.param_count; i++) {
                walk_type(n, &e->u.lambda.param_types[i]);
            }
            walk_type(n, &e->u.lambda.iface);
            walk_type(n, &e->u.lambda.ret_type);
            for (int i = 0; i < e->u.lambda.cap_count; i++) {
                walk_type(n, &e->u.lambda.cap_types[i]);
            }
            for (int i = 0; i < e->u.lambda.body_count; i++) {
                walk_stmt(n, &e->u.lambda.body_items[i]);
            }
            break;
        case AST_EX_METHOD_REF:
            if (e->u.method_ref.type_name) resolve_slot(n, &e->u.method_ref.type_name);
            walk_expr(n, e->u.method_ref.receiver);
            walk_type(n, &e->u.method_ref.iface);
            walk_type(n, &e->u.method_ref.sam_ret);
            break;
        default:
            break;
    }
}

static void walk_stmt(Names *n, AstStmt *s) {
    if (!s) return;
    walk_type(n, &s->type);
    walk_expr(n, s->expr);
    walk_expr(n, s->index);
    walk_expr(n, s->index2);
    walk_expr(n, s->index3);
    walk_expr(n, s->object);
    walk_args(n, s->args, s->arg_count);
    walk_block(n, &s->then_block);
    walk_block(n, &s->else_block);
    if (s->for_init) walk_stmt(n, s->for_init);
    walk_expr(n, s->for_cond);
    if (s->for_update) walk_stmt(n, s->for_update);
    walk_block(n, &s->for_body);
    for (int i = 0; i < s->case_count; i++) walk_block(n, &s->cases[i].body);
    walk_block(n, &s->try_block);
    for (int i = 0; i < s->catch_count; i++) {
        if (s->catches[i].type_name) resolve_slot(n, &s->catches[i].type_name);
        walk_block(n, &s->catches[i].body);
    }
    if (s->has_finally) walk_block(n, &s->finally_block);
}

static void walk_block(Names *n, AstBlock *b) {
    if (!b) return;
    for (int i = 0; i < b->count; i++) walk_stmt(n, &b->items[i]);
}

static void walk_class(Names *n, AstClass *cl) {
    if (!cl) return;
    if (cl->super_name) resolve_slot(n, &cl->super_name);
    for (int i = 0; i < cl->iface_count; i++) {
        if (cl->ifaces[i]) resolve_slot(n, &cl->ifaces[i]);
    }
    for (int i = 0; i < cl->field_count; i++) {
        walk_type(n, &cl->fields[i].type);
        walk_expr(n, cl->fields[i].init);
    }
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        walk_type(n, &m->return_type);
        for (int k = 0; k < m->param_count; k++) walk_type(n, &m->params[k].type);
        walk_block(n, &m->body);
    }
}

int resolve_unit_names(AstProgram *program, const char *classpath) {
    if (!program) return -1;
    Names n;
    memset(&n, 0, sizeof(n));
    n.prog = program;
    n.pkg = program->pkg ? program->pkg : "";
    n.cp = (classpath && classpath[0]) ? classpath : ".";
    const char *boot = getenv("CSG_BOOTSTRAP");
    snprintf(n.boot, sizeof(n.boot), "%s", (boot && boot[0]) ? boot : "build/rt/bootstrap");

    if (program->class_count > 0) {
        n.decl = calloc((size_t)program->class_count, sizeof(*n.decl));
        if (!n.decl) return -1;
        /* 存副本：下面会把类声明的名字改写成二进制名，简单名表要保持原样 */
        for (int i = 0; i < program->class_count; i++) {
            n.decl[i] = dup_text(program->classes[i].name);
            if (n.decl[i]) n.decl_count++;
        }
    }

    /* 先解析所有引用，最后再改类声明的名字：AstTypeRef.cls 常直接借用
       AstClass.name（parser 里 ast_ty_object(cl->name)），引用没换完就改名字
       会让这些借用变成悬垂指针。 */
    for (int i = 0; i < program->class_count; i++) {
        walk_class(&n, &program->classes[i]);
    }
    for (int i = 0; i < program->class_count; i++) {
        AstClass *cl = &program->classes[i];
        if (cl->name && !has_slash(cl->name)) {
            char *bin = with_pkg(&n, cl->name);
            if (!bin) {
                for (int k = 0; k < n.decl_count; k++) free(n.decl[k]);
                free(n.decl);
                return -1;
            }
            replace_name(&n, &cl->name, bin);
        }
    }
    for (int i = 0; i < n.decl_count; i++) free(n.decl[i]);
    free(n.decl);
    return 0;
}