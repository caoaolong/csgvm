#include "sema.h"
#include "ast.h"
#include "classfile.h"
#include "classpath.h"
#include "csg.h"
#include "loader.h"
#include "names.h"
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct {
    char **names;
    AstTypeRef *types;
    int *uids;              /* 局部声明唯一编号，用于 effectively final */
    int *finals;            /* 1=final 局部变量（声明后不可再赋值） */
    int *const_kind;        /* ConstKind；0=非常量 */
    int32_t *const_values;
    int64_t *const_long_values;
    int count;
    int cap;
} SemaLocals;

typedef enum {
    CONST_NONE = 0,
    CONST_INT,
    CONST_LONG,
    CONST_BOOL
} ConstKind;

typedef struct {
    ConstKind kind;
    int32_t i;
    int64_t l;
} ConstValue;

/* resolve 期记下的捕获点：方法结束时对照 mutated_uids 做 effectively final 检查 */
typedef struct {
    AstExpr *site;          /* lambda 或方法引用节点（定位诊断） */
    int uid;
} EfinalCap;

/* 类型表的一项：一个已声明的类型（类或接口）。
   类的 super 指父类，接口的 super 恒为 -1（父接口都记在 ifaces 里），
   这样「类继承链」与「接口扩展图」两种关系不会混在一起。 */
typedef struct {
    const AstClass *decl;
    int super;          /* 父类在表里的下标；-1 表示 java/lang/Object 或接口 */
    int *ifaces;        /* 直接父接口下标，长度 iface_count */
    int iface_count;
    int ifaces_cap;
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
    int in_instance_field_init; /* 正在检查非 static 字段初始化式 */
    ClassInfo *classes;
    int class_count;
    SemaLocals locals;
    int *marks;
    int mark_count;
    int mark_cap;
    char **scratch;             /* 外部描述符解析出的类名，分析结束时统一释放 */
    int scratch_count;
    int scratch_cap;
    int switch_depth;
    int loop_depth;
    int switch_expr_depth;
    AstTypeRef switch_yield_type;
    struct {
        const char *name;
        int is_loop;
    } labels[64];
    int label_count;
    /* 当前所在的 try 块 catch 上下文（仅 try 体与资源初始化期间压栈） */
    struct {
        const AstCatch *catches;
        int count;
    } try_ctx[32];
    int try_depth;
    int failed;
    /* lambda 捕获分析：body resolve 时记录每一层 lambda 的外围局部变量 */
    struct {
        AstExpr *node;
        int base_count;
    } lambdas[32];
    int lambda_depth;
    /* lambda 体的 return 目标类型（覆盖当前方法返回类型） */
    AstTypeRef ret_override;
    int has_ret_override;
    /* 泛型方法返回变量推断：lambda 首轮按擦除上界检查时收集实际 return 类型。 */
    AstTypeRef lambda_join_ret;
    int lambda_has_return;
    int lambda_return_collect;
    /* effectively final：当前方法内局部赋值与捕获登记 */
    int next_local_uid;
    int *mutated_uids;
    int mutated_count;
    int mutated_cap;
    EfinalCap *efinal_caps;
    int efinal_count;
    int efinal_cap;
    /* final 字段在当前方法内已赋值过的声明指针（每方法重置），
       用来拦构造器/<clinit> 里的二次赋值。 */
    const AstField **final_written;
    int final_written_count;
    int final_written_cap;
    /* static final 常量字段的按需求值缓存；status: 1=求值中,2=常量,3=非常量 */
    const AstField **const_fields;
    unsigned char *const_field_status;
    unsigned char *const_field_kind;
    int32_t *const_field_values;
    int64_t *const_field_long_values;
    int const_field_count;
    int const_field_cap;
} Sema;

static int locals_find(const SemaLocals *l, const char *name);
static int field_lookup(const Sema *S, const char *cls_name, const char *name,
                        FieldRef *out);
static int sema_const_value(Sema *S, const AstExpr *e, ConstValue *out);
static int static_field_const_value(Sema *S, const char *owner,
                                    const char *name, ConstValue *out);
static int check_checked_exception_type(Sema *S, AstTypeRef t, int line, int col);
static int check_checked_exception_names(Sema *S, char **names, int count,
                                         int line, int col);
static int check_ast_method_throws(Sema *S, const AstMethod *m, int line, int col);
static int check_resource_close_throws(Sema *S, AstTypeRef rt, int line, int col);

static void fail_at(Sema *S, int line, int col, const char *msg) {
    if (S->failed) return;
    const char *src = (S->cls && S->cls->src_name && S->cls->src_name[0])
                          ? S->cls->src_name
                          : S->src_name;
    fprintf(stderr, "%s:%d:%d: error: %s\n", src, line, col, msg);
    S->failed = 1;
}

/* 标签目标语句的循环属性：嵌套标签展开到最终语句判断。 */
static const AstStmt *label_target_stmt(const AstStmt *s) {
    while (s && s->kind == AST_ST_LABEL) s = s->labeled_stmt;
    return s;
}

static int stmt_is_loop_target(const AstStmt *s) {
    const AstStmt *t = label_target_stmt(s);
    return t && (t->kind == AST_ST_WHILE || t->kind == AST_ST_DO ||
                 t->kind == AST_ST_FOR);
}

static int control_label_push(Sema *S, const char *name, int is_loop,
                              int line, int col) {
    for (int i = 0; i < S->label_count; i++) {
        if (S->labels[i].name && strcmp(S->labels[i].name, name) == 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "label '%s' already defined", name);
            fail_at(S, line, col, msg);
            return -1;
        }
    }
    if (S->label_count >= (int)(sizeof(S->labels) / sizeof(S->labels[0]))) {
        fail_at(S, line, col, "too many nested labels");
        return -1;
    }
    S->labels[S->label_count].name = name;
    S->labels[S->label_count].is_loop = is_loop;
    S->label_count++;
    return 0;
}

static void control_label_pop(Sema *S) {
    if (S->label_count > 0) S->label_count--;
}

static int find_active_label(const Sema *S, const char *name) {
    for (int i = S->label_count - 1; i >= 0; i--) {
        if (S->labels[i].name && strcmp(S->labels[i].name, name) == 0) return i;
    }
    return -1;
}

static int check_break_continue(Sema *S, const AstStmt *s, int is_continue) {
    if (s->label) {
        int idx = find_active_label(S, s->label);
        if (idx < 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "undefined label: %s", s->label);
            fail_at(S, s->line, s->col, msg);
            return -1;
        }
        if (is_continue && !S->labels[idx].is_loop) {
            char msg[160];
            snprintf(msg, sizeof(msg), "continue label '%s' does not name a loop",
                     s->label);
            fail_at(S, s->line, s->col, msg);
            return -1;
        }
        return 0;
    }
    if (is_continue) {
        if (S->loop_depth <= 0) {
            fail_at(S, s->line, s->col, "continue outside of loop");
            return -1;
        }
    } else if (S->loop_depth <= 0 && S->switch_depth <= 0) {
        fail_at(S, s->line, s->col, "break statement not inside switch");
        return -1;
    }
    return 0;
}

static int is_int_type(AstTypeRef t) {
    /* byte/short/char/boolean 在 JVM 操作数栈上都使用 int 槽；
       源码类型兼容性由 ty_assignable / invocation_arg_compatible 单独约束。 */
    return t.kind == AST_TY_INT || t.kind == AST_TY_BOOL ||
           t.kind == AST_TY_BYTE || t.kind == AST_TY_SHORT ||
           t.kind == AST_TY_CHAR;
}

/* 需要数值提升的整数运算操作数；不包含 boolean。 */
static int is_integral_type(AstTypeRef t) {
    return t.kind == AST_TY_INT || t.kind == AST_TY_BYTE ||
           t.kind == AST_TY_SHORT || t.kind == AST_TY_CHAR;
}

static int is_long_type(AstTypeRef t) {
    return t.kind == AST_TY_LONG;
}

static int is_float_type(AstTypeRef t) {
    return t.kind == AST_TY_FLOAT;
}

static int is_double_type(AstTypeRef t) {
    return t.kind == AST_TY_DOUBLE;
}

/* 数值类型的 JVM 分类等级；boolean 不参与数值宽化。 */
static int numeric_category(AstTypeRef t) {
    switch (t.kind) {
        case AST_TY_BYTE:
        case AST_TY_SHORT:
        case AST_TY_CHAR:
        case AST_TY_INT:
            return 0;
        case AST_TY_LONG:
            return 1;
        case AST_TY_FLOAT:
            return 2;
        case AST_TY_DOUBLE:
            return 3;
        default:
            return -1;
    }
}

static const char *primitive_type_name(AstTypeRef t) {
    switch (t.kind) {
        case AST_TY_BYTE: return "byte";
        case AST_TY_SHORT: return "short";
        case AST_TY_CHAR: return "char";
        case AST_TY_INT: return "int";
        case AST_TY_LONG: return "long";
        case AST_TY_FLOAT: return "float";
        case AST_TY_DOUBLE: return "double";
        case AST_TY_BOOL: return "boolean";
        default: return NULL;
    }
}

static int primitive_type_from_name(const char *name, AstType *kind) {
    if (!name || !kind) return 0;
    if (strcmp(name, "byte") == 0) *kind = AST_TY_BYTE;
    else if (strcmp(name, "short") == 0) *kind = AST_TY_SHORT;
    else if (strcmp(name, "char") == 0) *kind = AST_TY_CHAR;
    else if (strcmp(name, "int") == 0) *kind = AST_TY_INT;
    else if (strcmp(name, "long") == 0) *kind = AST_TY_LONG;
    else if (strcmp(name, "float") == 0) *kind = AST_TY_FLOAT;
    else if (strcmp(name, "double") == 0) *kind = AST_TY_DOUBLE;
    else if (strcmp(name, "boolean") == 0) *kind = AST_TY_BOOL;
    else return 0;
    return 1;
}

static int is_shift_op(AstBinOp op) {
    return op == AST_OP_SHL || op == AST_OP_SHR || op == AST_OP_USHR;
}

static int is_bit_op(AstBinOp op) {
    return op == AST_OP_AND || op == AST_OP_OR || op == AST_OP_XOR || is_shift_op(op);
}

/* ---------- 字符串与类型表 ---------- */

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int is_narrow_int_target(AstTypeRef t) {
    return t.kind == AST_TY_BYTE || t.kind == AST_TY_SHORT ||
           t.kind == AST_TY_CHAR;
}

static int narrow_int_between(AstTypeRef src, AstTypeRef dst) {
    return is_narrow_int_target(dst) &&
           numeric_category(src) == 0 && src.kind != dst.kind;
}

static int numeric_needs_narrow(AstExpr *e, AstTypeRef dst) {
    if (!e) return 0;
    return narrow_int_between(e->ty, dst);
}

static int const_to_long(const ConstValue *v, int64_t *out) {
    if (v->kind == CONST_LONG) { *out = v->l; return 1; }
    if (v->kind == CONST_INT) { *out = (int64_t)v->i; return 1; }
    return 0;
}

static int const_op_long(const ConstValue *a, const ConstValue *b,
                         AstBinOp op, ConstValue *out) {
    int64_t x, y;
    if (!const_to_long(a, &x) || !const_to_long(b, &y)) return 0;
    int64_t r;
    switch (op) {
        case AST_OP_ADD: r = x + y; break;
        case AST_OP_SUB: r = x - y; break;
        case AST_OP_MUL: r = x * y; break;
        case AST_OP_DIV:
            if (y == 0) return 0;
            r = (x == INT64_MIN && y == -1) ? x : (x / y);
            break;
        case AST_OP_REM:
            if (y == 0) return 0;
            r = (x == INT64_MIN && y == -1) ? 0 : (x % y);
            break;
        case AST_OP_AND: r = x & y; break;
        case AST_OP_OR:  r = x | y; break;
        case AST_OP_XOR: r = x ^ y; break;
        case AST_OP_SHL: r = x << (y & 63); break;
        case AST_OP_SHR: r = x >> (y & 63); break;
        case AST_OP_USHR: r = (int64_t)((uint64_t)x >> (y & 63)); break;
        default: return 0;
    }
    out->kind = CONST_LONG;
    out->i = 0;
    out->l = r;
    return 1;
}

static int const_op_int(const ConstValue *a, const ConstValue *b,
                        AstBinOp op, ConstValue *out) {
    if (a->kind != CONST_INT || b->kind != CONST_INT) return 0;
    int32_t x = a->i, y = b->i;
    uint32_t ux = (uint32_t)x, uy = (uint32_t)y;
    int32_t r;
    switch (op) {
        case AST_OP_ADD: r = (int32_t)(ux + uy); break;
        case AST_OP_SUB: r = (int32_t)(ux - uy); break;
        case AST_OP_MUL: r = (int32_t)(ux * uy); break;
        case AST_OP_DIV:
            if (y == 0) return 0;
            r = (x == INT32_MIN && y == -1) ? x : (x / y);
            break;
        case AST_OP_REM:
            if (y == 0) return 0;
            r = (x == INT32_MIN && y == -1) ? 0 : (x % y);
            break;
        case AST_OP_AND: r = (int32_t)(ux & uy); break;
        case AST_OP_OR:  r = (int32_t)(ux | uy); break;
        case AST_OP_XOR: r = (int32_t)(ux ^ uy); break;
        case AST_OP_SHL: r = (int32_t)(ux << (uy & 31u)); break;
        case AST_OP_SHR: r = x >> (y & 31); break;
        case AST_OP_USHR: r = (int32_t)(ux >> (uy & 31u)); break;
        default: return 0;
    }
    out->kind = CONST_INT;
    out->i = r;
    out->l = 0;
    return 1;
}

/* 只求值赋值转换/switch 标签/三元条件需要的编译期常量表达式；
   非常量、浮点、String、方法调用等返回 0。 */
static int sema_const_value(Sema *S, const AstExpr *e, ConstValue *out) {
    if (!e || !out) return 0;
    memset(out, 0, sizeof(*out));
    switch (e->kind) {
        case AST_EX_INT:
        case AST_EX_CHAR:
            out->kind = CONST_INT;
            out->i = e->u.int_value;
            return 1;
        case AST_EX_LONG:
            out->kind = CONST_LONG;
            out->l = e->u.long_value;
            return 1;
        case AST_EX_BOOL:
            out->kind = CONST_BOOL;
            out->i = e->u.int_value;
            return 1;
        case AST_EX_NAME: {
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx >= 0) {
                if (!S->locals.finals[idx] ||
                    S->locals.const_kind[idx] == CONST_NONE) {
                    return 0;
                }
                out->kind = (ConstKind)S->locals.const_kind[idx];
                out->i = S->locals.const_values[idx];
                out->l = S->locals.const_long_values[idx];
                return 1;
            }
            return static_field_const_value(S, S->cls ? S->cls->name : NULL,
                                            e->u.name.name, out);
        }
        case AST_EX_FIELD:
            if (!e->u.field.is_static) return 0;
            return static_field_const_value(S, e->u.field.decl_owner,
                                            e->u.field.name, out);
        case AST_EX_CAST: {
            AstType kind;
            ConstValue v;
            if (!e->u.typeop.type_name ||
                !primitive_type_from_name(e->u.typeop.type_name, &kind) ||
                !sema_const_value(S, e->u.typeop.operand, &v)) {
                return 0;
            }
            if (kind == AST_TY_LONG) {
                int64_t l;
                if (!const_to_long(&v, &l)) return 0;
                out->kind = CONST_LONG;
                out->l = l;
                return 1;
            }
            if (kind != AST_TY_BYTE && kind != AST_TY_SHORT &&
                kind != AST_TY_CHAR && kind != AST_TY_INT) {
                return 0;
            }
            if (v.kind != CONST_INT) return 0;
            int32_t x = v.i;
            if (kind == AST_TY_BYTE) x = (int32_t)(int8_t)x;
            else if (kind == AST_TY_SHORT) x = (int32_t)(int16_t)x;
            else if (kind == AST_TY_CHAR) x &= 0xffff;
            out->kind = CONST_INT;
            out->i = x;
            return 1;
        }
        case AST_EX_NEG: {
            ConstValue v;
            if (!sema_const_value(S, e->u.operand, &v)) return 0;
            if (v.kind == CONST_LONG) {
                out->kind = CONST_LONG;
                out->l = (int64_t)(-(uint64_t)v.l);
                return 1;
            }
            if (v.kind != CONST_INT) return 0;
            out->kind = CONST_INT;
            out->i = (int32_t)(0u - (uint32_t)v.i);
            return 1;
        }
        case AST_EX_BITNOT: {
            ConstValue v;
            if (!sema_const_value(S, e->u.operand, &v)) return 0;
            if (v.kind == CONST_LONG) {
                out->kind = CONST_LONG;
                out->l = ~v.l;
                return 1;
            }
            if (v.kind != CONST_INT) return 0;
            out->kind = CONST_INT;
            out->i = ~v.i;
            return 1;
        }
        case AST_EX_NOT: {
            ConstValue v;
            if (!sema_const_value(S, e->u.operand, &v) || v.kind != CONST_BOOL) {
                return 0;
            }
            out->kind = CONST_BOOL;
            out->i = !v.i;
            return 1;
        }
        case AST_EX_LOGIC: {
            ConstValue a, b;
            if (!sema_const_value(S, e->u.logic.lhs, &a) ||
                !sema_const_value(S, e->u.logic.rhs, &b) ||
                a.kind != CONST_BOOL || b.kind != CONST_BOOL) {
                return 0;
            }
            out->kind = CONST_BOOL;
            out->i = e->u.logic.op == AST_LOGI_AND ? (a.i && b.i) : (a.i || b.i);
            return 1;
        }
        case AST_EX_CMP: {
            ConstValue a, b;
            if (!sema_const_value(S, e->u.cmp.lhs, &a) ||
                !sema_const_value(S, e->u.cmp.rhs, &b)) {
                return 0;
            }
            int64_t x, y;
            int cmp;
            if (a.kind == CONST_BOOL && b.kind == CONST_BOOL) {
                cmp = (a.i != 0) - (b.i != 0);
            } else if (const_to_long(&a, &x) && const_to_long(&b, &y)) {
                cmp = (x > y) - (x < y);
            } else {
                return 0;
            }
            int r;
            switch (e->u.cmp.op) {
                case AST_CMP_LT: r = cmp < 0; break;
                case AST_CMP_LE: r = cmp <= 0; break;
                case AST_CMP_GT: r = cmp > 0; break;
                case AST_CMP_GE: r = cmp >= 0; break;
                case AST_CMP_EQ: r = cmp == 0; break;
                case AST_CMP_NE: r = cmp != 0; break;
                default: return 0;
            }
            out->kind = CONST_BOOL;
            out->i = r;
            return 1;
        }
        case AST_EX_BIN: {
            ConstValue a, b;
            if (!sema_const_value(S, e->u.bin.lhs, &a) ||
                !sema_const_value(S, e->u.bin.rhs, &b)) {
                return 0;
            }
            if (a.kind == CONST_LONG || b.kind == CONST_LONG) {
                return const_op_long(&a, &b, e->u.bin.op, out);
            }
            return const_op_int(&a, &b, e->u.bin.op, out);
        }
        case AST_EX_COND: {
            ConstValue c;
            if (!sema_const_value(S, e->u.cond.cond, &c) ||
                c.kind != CONST_BOOL) {
                return 0;
            }
            return sema_const_value(S, c.i ? e->u.cond.then_expr
                                          : e->u.cond.else_expr, out);
        }
        default:
            return 0;
    }
}

static int sema_int_const_value(Sema *S, const AstExpr *e, int32_t *out) {
    ConstValue v;
    if (!sema_const_value(S, e, &v) || v.kind != CONST_INT) return 0;
    *out = v.i;
    return 1;
}

static int constant_fits_narrow(Sema *S, AstExpr *e, AstTypeRef dst) {
    if (!e || !is_integral_type(e->ty)) return 0;
    int32_t v;
    if (!sema_int_const_value(S, e, &v)) return 0;
    if (dst.kind == AST_TY_BYTE) return v >= -128 && v <= 127;
    if (dst.kind == AST_TY_SHORT) return v >= -32768 && v <= 32767;
    if (dst.kind == AST_TY_CHAR) return v >= 0 && v <= 65535;
    return 0;
}

static const char *boxed_internal_name(AstTypeRef t);
static const char *sema_intern(Sema *S, const char *s);
static int is_box_target(const Sema *S, AstTypeRef dst, AstTypeRef src);
static AstTypeRef unboxed_type_ref(AstTypeRef t);
static int ty_same(AstTypeRef a, AstTypeRef b);
static int adapt_unbox_expr(Sema *S, AstExpr **ep, AstTypeRef dst);
static int adapt_unbox_operand(Sema *S, AstExpr **ep);
static int class_name_is_sub(const Sema *S, const char *src, const char *dst);
static int synthesize_reference_cast(Sema *S, AstExpr **ep, AstTypeRef dst);

static int synthesize_primitive_cast(Sema *S, AstExpr **ep, AstTypeRef dst) {
    AstExpr *e = ep ? *ep : NULL;
    const char *name = primitive_type_name(dst);
    if (!e || !name) return 0;
    AstExpr *cast = ast_alloc_expr();
    char *owned = dup_text(name);
    if (!cast || !owned) {
        free(cast);
        free(owned);
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    cast->kind = AST_EX_CAST;
    cast->line = e->line;
    cast->col = e->col;
    cast->ty = dst;
    cast->u.typeop.operand = e;
    cast->u.typeop.type_name = owned;
    *ep = cast;
    return 0;
}

/* 三元引用汇合点显式补 checkcast，使两个分支在字节码 StackMap 中具有相同的
   公共父类型；引用宽化/向下转型在运行期仍由 JVM 校验。 */
static int synthesize_reference_cast(Sema *S, AstExpr **ep, AstTypeRef dst) {
    AstExpr *e = ep ? *ep : NULL;
    const char *name = dst.kind == AST_TY_OBJECT ? dst.cls : NULL;
    if (!e || !name) return 0;

    AstExpr *cast = ast_alloc_expr();
    char *owned = dup_text(name);
    if (!cast || !owned) {
        free(cast);
        free(owned);
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    cast->kind = AST_EX_CAST;
    cast->line = e->line;
    cast->col = e->col;
    cast->ty = dst;
    cast->u.typeop.operand = e;
    cast->u.typeop.type_name = owned;
    *ep = cast;
    return 0;
}

static char primitive_desc_char(AstTypeRef t) {
    switch (t.kind) {
        case AST_TY_BOOL: return 'Z';
        case AST_TY_BYTE: return 'B';
        case AST_TY_CHAR: return 'C';
        case AST_TY_SHORT: return 'S';
        case AST_TY_INT: return 'I';
        case AST_TY_LONG: return 'J';
        case AST_TY_FLOAT: return 'F';
        case AST_TY_DOUBLE: return 'D';
        default: return 0;
    }
}

/* 装箱转换在 AST 层落成 Wrapper.valueOf(primitive)，使 lower/codegen 继续走
   普通静态调用链路；JDK 字节码校验器也能看到标准 invokestatic。 */
static int synthesize_box_call(Sema *S, AstExpr **ep) {
    AstExpr *e = ep ? *ep : NULL;
    const char *wrapper = e ? boxed_internal_name(e->ty) : NULL;
    char pd = e ? primitive_desc_char(e->ty) : 0;
    if (!e || !wrapper || pd == 0) return 0;

    char desc[160];
    int dn = snprintf(desc, sizeof(desc), "(%c)L%s;", pd, wrapper);
    if (dn <= 0 || (size_t)dn >= sizeof(desc)) return -1;

    AstExpr *call = ast_alloc_expr();
    AstExpr **args = call ? malloc(sizeof(*args)) : NULL;
    char *owner = dup_text(wrapper);
    char *name = dup_text("valueOf");
    char *desc_copy = dup_text(desc);
    if (!call || !args || !owner || !name || !desc_copy) {
        free(call);
        free(args);
        free(owner);
        free(name);
        free(desc_copy);
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }

    call->kind = AST_EX_CALL;
    call->line = e->line;
    call->col = e->col;
    call->ty = ast_ty_object(wrapper);
    call->ty.cls = sema_intern(S, wrapper);
    call->u.call.owner = owner;
    call->u.call.decl_owner = dup_text(wrapper);
    call->u.call.name = name;
    call->u.call.desc = desc_copy;
    call->u.call.receiver = NULL;
    call->u.call.args = args;
    call->u.call.arg_count = 1;
    call->u.call.invoke_kind = AST_CALL_STATIC;
    call->u.call.owner_iface = 0;
    call->u.call.varargs_pack_from = -1;
    call->u.call.varargs_elem = ast_ty_builtin(AST_TY_VOID);
    args[0] = e;
    if (!call->u.call.decl_owner) {
        /* AST 释放会统一释放其余字段；这里只需补上 OOM 诊断。 */
        fail_at(S, e->line, e->col, "out of memory");
        *ep = call;
        return -1;
    }

    *ep = call;
    return 0;
}

static int adapt_boxing_expr(Sema *S, AstExpr **ep, AstTypeRef dst) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e || !boxed_internal_name(e->ty) || !is_box_target(S, dst, e->ty))
        return 0;
    return synthesize_box_call(S, ep);
}

static const char *unbox_method_name(AstType kind) {
    switch (kind) {
        case AST_TY_BOOL: return "booleanValue";
        case AST_TY_BYTE: return "byteValue";
        case AST_TY_CHAR: return "charValue";
        case AST_TY_SHORT: return "shortValue";
        case AST_TY_INT: return "intValue";
        case AST_TY_LONG: return "longValue";
        case AST_TY_FLOAT: return "floatValue";
        case AST_TY_DOUBLE: return "doubleValue";
        default: return NULL;
    }
}

/* 拆箱在 AST 层落成 Wrapper.xxxValue() 虚调用，继续复用普通实例方法代码生成。 */
static int synthesize_unbox_call(Sema *S, AstExpr **ep) {
    AstExpr *e = ep ? *ep : NULL;
    AstTypeRef prim = e ? unboxed_type_ref(e->ty) : ast_ty_builtin(AST_TY_VOID);
    const char *wrapper = boxed_internal_name(prim);
    const char *method = unbox_method_name(prim.kind);
    char pd = primitive_desc_char(prim);
    if (!e || !wrapper || !method || pd == 0) return 0;

    char desc[64];
    int dn = snprintf(desc, sizeof(desc), "()%c", pd);
    if (dn <= 0 || (size_t)dn >= sizeof(desc)) return -1;

    AstExpr *call = ast_alloc_expr();
    char *owner = dup_text(wrapper);
    char *name = dup_text(method);
    char *desc_copy = dup_text(desc);
    if (!call || !owner || !name || !desc_copy) {
        free(call);
        free(owner);
        free(name);
        free(desc_copy);
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }

    call->kind = AST_EX_CALL;
    call->line = e->line;
    call->col = e->col;
    call->ty = prim;
    call->u.call.owner = owner;
    call->u.call.decl_owner = dup_text(wrapper);
    call->u.call.name = name;
    call->u.call.desc = desc_copy;
    call->u.call.receiver = e;
    call->u.call.args = NULL;
    call->u.call.arg_count = 0;
    call->u.call.invoke_kind = AST_CALL_VIRTUAL;
    call->u.call.owner_iface = 0;
    call->u.call.varargs_pack_from = -1;
    call->u.call.varargs_elem = ast_ty_builtin(AST_TY_VOID);
    if (!call->u.call.decl_owner) {
        fail_at(S, e->line, e->col, "out of memory");
        *ep = call;
        return -1;
    }

    *ep = call;
    return 0;
}

/* 目标为原始类型时拆箱；拆箱后的宽化/常量窄化仍交给数值适配处理。
   类型不匹配时不在这里报错，保留调用点原有的 assignment/invocation 诊断。 */
static int adapt_unbox_expr(Sema *S, AstExpr **ep, AstTypeRef dst) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e) return 0;
    AstTypeRef src_prim = unboxed_type_ref(e->ty);
    if (src_prim.kind == AST_TY_VOID || dst.kind == AST_TY_VOID) return 0;

    int allowed = 0;
    if (dst.kind == AST_TY_BOOL) {
        allowed = src_prim.kind == AST_TY_BOOL;
    } else if (numeric_category(dst) >= 0 && numeric_category(src_prim) >= 0) {
        allowed = 1;
    }
    if (!allowed) return 0;
    return synthesize_unbox_call(S, ep);
}

/* 数值运算符没有预先给定目标类型：只要操作数是包装类型，就按其精确原始类型拆箱。
   ==/!= 两个包装引用相遇时不能走这里，否则会错误地把引用比较变成值比较。 */
static int adapt_unbox_operand(Sema *S, AstExpr **ep) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e || unboxed_type_ref(e->ty).kind == AST_TY_VOID) return 0;
    return synthesize_unbox_call(S, ep);
}

/* 数值适配：跨分类宽化，或在允许时合成窄化 cast。 */
static int adapt_numeric_ex(Sema *S, AstExpr **ep, AstTypeRef dst,
                            int allow_narrow) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e) return 0;
    int sc = numeric_category(e->ty);
    int dc = numeric_category(dst);
    int narrow_int = numeric_needs_narrow(e, dst);
    if (sc < 0 || dc < 0) return 0;
    if (narrow_int) {
        if (!allow_narrow) return 0;
        return synthesize_primitive_cast(S, ep, dst);
    }
    if (dc <= sc) return 0;
    return synthesize_primitive_cast(S, ep, dst);
}

static int adapt_numeric_expr(Sema *S, AstExpr **ep, AstTypeRef dst) {
    /* 方法实参/二元提升等既有路径仍由调用点决定是否允许窄化；
       当前保留教学编译器此前的窄化适配行为。 */
    return adapt_numeric_ex(S, ep, dst, 1);
}

static int invocation_numeric_allowed(AstTypeRef dst, AstTypeRef src);

/* 调用/赋值转换共用的数值目标展开：精确包装目标先展开成其原始类型，
   使 int→long→Long、Integer→long 等组合转换能复用同一套宽化逻辑。 */
static AstTypeRef numeric_conversion_target(AstTypeRef dst, AstExpr *e) {
    AstTypeRef box_prim = unboxed_type_ref(dst);
    if (box_prim.kind != AST_TY_VOID && e &&
        numeric_category(e->ty) >= 0) {
        return box_prim;
    }
    return dst;
}

/* JLS 5.3 调用上下文：只合成宽化转换；窄化必须由源码显式 cast。 */
static int adapt_invocation_expr(Sema *S, AstExpr **ep, AstTypeRef dst) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e) return 0;

    AstTypeRef dst_box_prim = unboxed_type_ref(dst);
    if (dst_box_prim.kind != AST_TY_VOID &&
        unboxed_type_ref(e->ty).kind != AST_TY_VOID &&
        !ty_same(dst, e->ty)) {
        if (adapt_unbox_expr(S, ep, dst_box_prim) != 0) return -1;
    } else if (dst_box_prim.kind == AST_TY_VOID) {
        if (adapt_unbox_expr(S, ep, dst) != 0) return -1;
    }

    e = *ep;
    AstTypeRef num_dst = numeric_conversion_target(dst, e);
    if (numeric_category(num_dst) >= 0 && numeric_category(e->ty) >= 0 &&
        !invocation_numeric_allowed(num_dst, e->ty)) {
        fail_at(S, e->line, e->col,
                "possible lossy conversion; required explicit cast");
        return -1;
    }
    if (adapt_numeric_ex(S, ep, num_dst, 0) != 0) return -1;
    return adapt_boxing_expr(S, ep, dst);
}

/* JLS 5.2 赋值上下文：窄化只接受可表示的 int 常量；复合赋值由 JLS 自动 cast。 */
static int adapt_assignment_expr(Sema *S, AstExpr **ep, AstTypeRef dst,
                                 int compound_assignment) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e) return 0;

    AstTypeRef dst_box_prim = unboxed_type_ref(dst);
    if (dst_box_prim.kind != AST_TY_VOID &&
        unboxed_type_ref(e->ty).kind != AST_TY_VOID &&
        !ty_same(dst, e->ty)) {
        if (adapt_unbox_expr(S, ep, dst_box_prim) != 0) return -1;
    } else if (dst_box_prim.kind == AST_TY_VOID) {
        if (adapt_unbox_expr(S, ep, dst) != 0) return -1;
    }

    e = *ep;
    AstTypeRef num_dst = numeric_conversion_target(dst, e);
    if (numeric_needs_narrow(e, num_dst)) {
        if (!compound_assignment && !constant_fits_narrow(S, e, num_dst)) {
            const char *tn = primitive_type_name(num_dst);
            fail_at(S, e->line, e->col,
                    tn ? "possible lossy conversion; required explicit cast"
                       : "assignment type mismatch");
            return -1;
        }
        if (synthesize_primitive_cast(S, ep, num_dst) != 0) return -1;
    } else if (adapt_numeric_ex(S, ep, num_dst, 0) != 0) {
        return -1;
    }
    return adapt_boxing_expr(S, ep, dst);
}

/* 复合赋值 op= 的运算类型：普通运算符按二元数值提升；移位运算符分别提升。
   目标旧值由 codegen 按目标类型读出，因此这里只适配右值。 */
static int prepare_compound_rhs(Sema *S, AstTypeRef dst, AstExpr **rhs,
                                AstBinOp op, int line, int col,
                                AstTypeRef *result_type) {
    AstExpr *e = rhs ? *rhs : NULL;
    if (!e) return 0;
    if (adapt_unbox_expr(S, rhs, dst) != 0) return -1;
    e = rhs ? *rhs : NULL;
    int dc = numeric_category(dst);
    int rc = numeric_category(e->ty);
    int shift = op == AST_OP_SHL || op == AST_OP_SHR || op == AST_OP_USHR;
    if (dc < 0 || rc < 0 ||
        (shift && (!is_integral_type(dst) || !is_integral_type(e->ty)))) {
        fail_at(S, line, col, "compound assignment requires numeric operands");
        return -1;
    }

    AstType kind;
    if (shift) {
        kind = dst.kind == AST_TY_LONG ? AST_TY_LONG : AST_TY_INT;
    } else {
        int maxc = dc > rc ? dc : rc;
        if (maxc == 3) kind = AST_TY_DOUBLE;
        else if (maxc == 2) kind = AST_TY_FLOAT;
        else if (maxc == 1) kind = AST_TY_LONG;
        else kind = AST_TY_INT;
    }
    AstTypeRef promoted = ast_ty_builtin(kind);
    if (adapt_numeric_ex(S, rhs, promoted, 0) != 0) return -1;
    if (result_type) *result_type = promoted;
    return 0;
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

static int class_is_interface(const Sema *S, int ci) {
    return ci >= 0 && ci < S->class_count && S->classes[ci].decl->is_interface;
}

/* src 是否是 dst 本身、dst 的子类，或者（传递地）实现了 dst 这个接口。
   两张图要一起走：先沿 super 链（类继承），再对链上每个类型的直接接口
   递归——这正是 JLS 4.10.2 的子类型定义。 */
static int class_is_sub_rec(const Sema *S, int src, int dst, int depth) {
    if (src < 0 || dst < 0 || depth > 32) return 0;
    int guard = 0;
    for (int c = src; c >= 0 && guard++ <= S->class_count;
         c = S->classes[c].super) {
        if (c == dst) return 1;
    }
    guard = 0;
    for (int c = src; c >= 0 && guard++ <= S->class_count;
         c = S->classes[c].super) {
        for (int k = 0; k < S->classes[c].iface_count; k++) {
            if (class_is_sub_rec(S, S->classes[c].ifaces[k], dst, depth + 1)) {
                return 1;
            }
        }
    }
    return 0;
}

/* src 是否是 dst 的同类或子类（含接口实现关系） */
static int class_is_sub(const Sema *S, int src, int dst) {
    return class_is_sub_rec(S, src, dst, 0);
}

static int classpath_super_name(const Sema *S, const char *name, char *buf, size_t cap) {
    if (!name || !buf || cap == 0) return -1;
    int ci = class_index(S, name);
    if (ci >= 0) {
        const ClassInfo *c = &S->classes[ci];
        if (c->decl->super_name) {
            snprintf(buf, cap, "%s", c->decl->super_name);
            return 0;
        }
        if (c->super >= 0 && S->classes[c->super].decl->name) {
            snprintf(buf, cap, "%s", S->classes[c->super].decl->name);
            return 0;
        }
        return -1;
    }
    uint8_t *data = NULL;
    size_t len = 0;
    if (cp_read_class(S->classpath, name, &data, &len) != 0) return -1;
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    if (cf_read(data, len, &cf) != 0) {
        free(data);
        return -1;
    }
    free(data);
    if (cf.super_class == 0) {
        cf_free(&cf);
        return -1;
    }
    const char *sup = cf_utf8(&cf, cf.cp[cf.super_class].u.class_ref.name_index);
    if (!sup) {
        cf_free(&cf);
        return -1;
    }
    snprintf(buf, cap, "%s", sup);
    cf_free(&cf);
    return 0;
}

static int classpath_is_interface(Sema *S, const char *name) {
    uint8_t *data = NULL;
    size_t len = 0;
    if (!name || cp_read_class(S->classpath, name, &data, &len) != 0) return -1;
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    int rc = cf_read(data, len, &cf);
    free(data);
    if (rc != 0) return -1;
    int is_iface = (cf.access_flags & ACC_INTERFACE) ? 1 : 0;
    cf_free(&cf);
    return is_iface;
}

static int binary_is_subtype_named(const Sema *S, const char *src, const char *dst,
                                   int depth) {
    if (!src || !dst || depth > 32) return 0;
    if (strcmp(src, dst) == 0) return 1;
    int si = class_index(S, src);
    int di = class_index(S, dst);
    if (si >= 0 && di >= 0) return class_is_sub(S, si, di);

    char sup[256];
    if (classpath_super_name(S, src, sup, sizeof(sup)) == 0 &&
        binary_is_subtype_named(S, sup, dst, depth + 1))
        return 1;

    if (si >= 0) {
        const AstClass *k = S->classes[si].decl;
        if (k) {
            for (int i = 0; i < k->iface_count; i++) {
                if (k->ifaces[i] &&
                    binary_is_subtype_named(S, k->ifaces[i], dst, depth + 1))
                    return 1;
            }
        }
        return 0;
    }

    uint8_t *data = NULL;
    size_t len = 0;
    if (cp_read_class(S->classpath, src, &data, &len) != 0) return 0;

    ClassFile cf;
    if (cf_read(data, len, &cf) != 0) {
        free(data);
        return 0;
    }
    free(data);
    for (uint16_t i = 0; i < cf.interfaces_count; i++) {
        uint16_t name_idx = cf.cp[cf.interfaces[i]].u.class_ref.name_index;
        const char *iname = cf_utf8(&cf, name_idx);
        if (iname && binary_is_subtype_named(S, iname, dst, depth + 1)) {
            cf_free(&cf);
            return 1;
        }
    }
    cf_free(&cf);
    return 0;
}

static int is_ref_type(AstTypeRef t);

static int type_is_throwable(Sema *S, AstTypeRef t) {
    if (!is_ref_type(t)) return 0;
    if (t.kind != AST_TY_OBJECT || !t.cls) return 0;
    if (class_index(S, t.cls) < 0 && !cp_has_class(S->classpath, t.cls)) return 0;
    return binary_is_subtype_named(S, t.cls, "java/lang/Throwable", 0) ||
           binary_is_subtype_named(S, t.cls, "Throwable", 0);
}

/* 两个类是否同一个包（JLS 6.6）。名字都是二进制名，取最后一个 '/' 之前的部分比较；
   默认包（没有 '/'）之间视为同包。 */
static int same_package(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *sa = strrchr(a, '/');
    const char *sb = strrchr(b, '/');
    size_t na = sa ? (size_t)(sa - a) : 0;
    size_t nb = sb ? (size_t)(sb - b) : 0;
    return na == nb && (na == 0 || strncmp(a, b, na) == 0);
}

/* JLS 6.6 的访问判定：当前类（S->cls）能否访问 decl_cls 里声明的成员。
   private 只对本类开放；protected 在同包内等同 public，跨包还要求使用方是
   声明方的子类；包可见只在同包内成立。 */
static int same_nest_host(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *da = strchr(a, '$');
    const char *db = strchr(b, '$');
    size_t la = da ? (size_t)(da - a) : strlen(a);
    size_t lb = db ? (size_t)(db - b) : strlen(b);
    return la == lb && strncmp(a, b, la) == 0;
}

static int access_allowed(const Sema *S, int access, const char *decl_cls) {
    const char *use_cls = S->cls ? S->cls->name : NULL;
    switch (access) {
        case AST_ACCESS_PUBLIC:
            return 1;
        case AST_ACCESS_PRIVATE:
            return use_cls && decl_cls &&
                   (strcmp(use_cls, decl_cls) == 0 ||
                    same_nest_host(use_cls, decl_cls));
        case AST_ACCESS_PROTECTED:
            return same_package(use_cls, decl_cls) ||
                   class_is_sub(S, class_index(S, use_cls), class_index(S, decl_cls));
        case AST_ACCESS_PACKAGE:
        default:
            return same_package(use_cls, decl_cls);
    }
}

static const char *access_text(int access) {
    switch (access) {
        case AST_ACCESS_PRIVATE: return "private";
        case AST_ACCESS_PROTECTED: return "protected";
        case AST_ACCESS_PUBLIC: return "public";
        default: return "package";
    }
}

/* 访问被拒时的诊断（javac 的措辞：'m()' has private access in A） */
static int access_check(Sema *S, int access, const char *decl_cls,
                        const char *what, int line, int col) {
    if (access_allowed(S, access, decl_cls)) return 0;
    /* 措辞对齐 javac：secret has private access in Vault */
    char msg[224];
    snprintf(msg, sizeof(msg), "%s has %s access in %s", what,
             access_text(access), decl_cls ? decl_cls : "?");
    fail_at(S, line, col, msg);
    return -1;
}

static int ty_same(AstTypeRef a, AstTypeRef b) {
    if (a.kind == AST_TY_STRING_ARRAY && b.kind == AST_TY_REF_ARRAY &&
        b.cls && strcmp(b.cls, "java/lang/String") == 0) return 1;
    if (b.kind == AST_TY_STRING_ARRAY && a.kind == AST_TY_REF_ARRAY &&
        a.cls && strcmp(a.cls, "java/lang/String") == 0) return 1;
    if (a.kind == AST_TY_STRING_ARRAY2 && b.kind == AST_TY_REF_ARRAY2 &&
        b.cls && strcmp(b.cls, "java/lang/String") == 0) return 1;
    if (b.kind == AST_TY_STRING_ARRAY2 && a.kind == AST_TY_REF_ARRAY2 &&
        a.cls && strcmp(a.cls, "java/lang/String") == 0) return 1;
    if (a.kind == AST_TY_STRING_ARRAY3 && b.kind == AST_TY_REF_ARRAY3 &&
        b.cls && strcmp(b.cls, "java/lang/String") == 0) return 1;
    if (b.kind == AST_TY_STRING_ARRAY3 && a.kind == AST_TY_REF_ARRAY3 &&
        a.cls && strcmp(a.cls, "java/lang/String") == 0) return 1;
    if (a.kind != b.kind) return 0;
    if (a.kind == AST_TY_OBJECT || a.kind == AST_TY_REF_ARRAY ||
        a.kind == AST_TY_REF_ARRAY2 || a.kind == AST_TY_REF_ARRAY3) {
        if (!a.cls || !b.cls) return 0;
        return strcmp(a.cls, b.cls) == 0;
    }
    return 1;
}

static int is_ref_type(AstTypeRef t) {
    return t.kind == AST_TY_STRING || t.kind == AST_TY_OBJECT || ast_ty_is_array(t);
}

static const char *boxed_internal_name(AstTypeRef t) {
    switch (t.kind) {
        case AST_TY_BOOL: return "java/lang/Boolean";
        case AST_TY_BYTE: return "java/lang/Byte";
        case AST_TY_CHAR: return "java/lang/Character";
        case AST_TY_SHORT: return "java/lang/Short";
        case AST_TY_INT: return "java/lang/Integer";
        case AST_TY_LONG: return "java/lang/Long";
        case AST_TY_FLOAT: return "java/lang/Float";
        case AST_TY_DOUBLE: return "java/lang/Double";
        default: return NULL;
    }
}

static AstTypeRef boxed_type_ref(AstTypeRef t) {
    const char *name = boxed_internal_name(t);
    return name ? ast_ty_object(name) : t;
}

static int wrapper_name_is(const char *cls, const char *binary,
                           const char *simple) {
    if (!cls) return 0;
    return strcmp(cls, binary) == 0 || strcmp(cls, simple) == 0;
}

/* 精确包装引用类型 → 原始类型；Number/Serializable 等超类型不参与拆箱。 */
static AstTypeRef unboxed_type_ref(AstTypeRef t) {
    if (t.kind != AST_TY_OBJECT || !t.cls)
        return ast_ty_builtin(AST_TY_VOID);
    if (wrapper_name_is(t.cls, "java/lang/Boolean", "Boolean"))
        return ast_ty_builtin(AST_TY_BOOL);
    if (wrapper_name_is(t.cls, "java/lang/Byte", "Byte"))
        return ast_ty_builtin(AST_TY_BYTE);
    if (wrapper_name_is(t.cls, "java/lang/Character", "Character"))
        return ast_ty_builtin(AST_TY_CHAR);
    if (wrapper_name_is(t.cls, "java/lang/Short", "Short"))
        return ast_ty_builtin(AST_TY_SHORT);
    if (wrapper_name_is(t.cls, "java/lang/Integer", "Integer"))
        return ast_ty_builtin(AST_TY_INT);
    if (wrapper_name_is(t.cls, "java/lang/Long", "Long"))
        return ast_ty_builtin(AST_TY_LONG);
    if (wrapper_name_is(t.cls, "java/lang/Float", "Float"))
        return ast_ty_builtin(AST_TY_FLOAT);
    if (wrapper_name_is(t.cls, "java/lang/Double", "Double"))
        return ast_ty_builtin(AST_TY_DOUBLE);
    return ast_ty_builtin(AST_TY_VOID);
}

/* 教学版 lambda 返回值合并：原始类型先归一到包装类型；同一类型保留，
   不同引用类型回退到 Object。完整 JLS lub 还会处理公共父类/接口与数组协变。 */
static AstTypeRef join_lambda_return(AstTypeRef a, AstTypeRef b) {
    if (a.kind == AST_TY_VOID) return b;
    if (b.kind == AST_TY_VOID) return a;
    if (!is_ref_type(a)) a = boxed_type_ref(a);
    if (!is_ref_type(b)) b = boxed_type_ref(b);
    if (a.kind == AST_TY_VOID || b.kind == AST_TY_VOID)
        return ast_ty_builtin(AST_TY_VOID);
    if (ty_same(a, b)) return a;
    return ast_ty_object("java/lang/Object");
}

static int is_java_object_type(AstTypeRef t) {
    return t.kind == AST_TY_OBJECT && t.cls &&
           (strcmp(t.cls, "Object") == 0 || strcmp(t.cls, "java/lang/Object") == 0);
}

/* JLS 4.10.3：任何数组类型都直接实现 Cloneable 与 java.io.Serializable。 */
static int array_interface_target(AstTypeRef t) {
    if (t.kind != AST_TY_OBJECT || !t.cls) return 0;
    return strcmp(t.cls, "java/lang/Cloneable") == 0 ||
           strcmp(t.cls, "Cloneable") == 0 ||
           strcmp(t.cls, "java/io/Serializable") == 0 ||
           strcmp(t.cls, "Serializable") == 0;
}

static int is_box_target(const Sema *S, AstTypeRef dst, AstTypeRef src) {
    const char *wrapper = boxed_internal_name(src);
    if (!wrapper || dst.kind != AST_TY_OBJECT || !dst.cls) return 0;

    /* 精确包装目标：允许先做原始宽化（调用上下文）或常量窄化（赋值上下文），
       真正的可表示性由适配阶段按上下文再检查。 */
    AstTypeRef dst_prim = unboxed_type_ref(dst);
    if (dst_prim.kind != AST_TY_VOID) {
        if (dst_prim.kind == AST_TY_BOOL || src.kind == AST_TY_BOOL)
            return dst_prim.kind == AST_TY_BOOL && src.kind == AST_TY_BOOL;
        if (numeric_category(dst_prim) < 0 || numeric_category(src) < 0)
            return 0;
        if (is_int_type(dst_prim) && is_int_type(src)) return 1;
        return invocation_numeric_allowed(dst_prim, src);
    }

    /* 装箱后可继续走引用宽化：Integer <: Number/Serializable/Object。 */
    return class_name_is_sub(S, wrapper, dst.cls);
}

static int is_ref_array1(AstTypeRef t) {
    return t.kind == AST_TY_REF_ARRAY || t.kind == AST_TY_STRING_ARRAY;
}

static int is_ref_array2(AstTypeRef t) {
    return t.kind == AST_TY_REF_ARRAY2 || t.kind == AST_TY_STRING_ARRAY2;
}

static int is_ref_array3(AstTypeRef t) {
    return t.kind == AST_TY_REF_ARRAY3 || t.kind == AST_TY_STRING_ARRAY3;
}

static AstTypeRef ref_array1_elem(AstTypeRef t) {
    if (t.kind == AST_TY_STRING_ARRAY) return ast_ty_builtin(AST_TY_STRING);
    if (t.kind == AST_TY_REF_ARRAY) {
        if (t.cls && strcmp(t.cls, "java/lang/String") == 0)
            return ast_ty_builtin(AST_TY_STRING);
        return ast_ty_object(t.cls);
    }
    return ast_ty_builtin(AST_TY_VOID);
}

static AstTypeRef ref_array2_elem(AstTypeRef t) {
    if (t.kind == AST_TY_STRING_ARRAY2) return ast_ty_builtin(AST_TY_STRING_ARRAY);
    if (t.kind == AST_TY_REF_ARRAY2) return ast_ty_ref_array(t.cls, 0);
    return ast_ty_builtin(AST_TY_VOID);
}

static AstTypeRef ref_array3_elem(AstTypeRef t) {
    if (t.kind == AST_TY_STRING_ARRAY3) return ast_ty_builtin(AST_TY_STRING_ARRAY2);
    if (t.kind == AST_TY_REF_ARRAY3) return ast_ty_ref_array(t.cls, 1);
    return ast_ty_builtin(AST_TY_VOID);
}

static int class_name_is_sub(const Sema *S, const char *src, const char *dst) {
    if (!src || !dst) return 0;
    if (strcmp(src, dst) == 0) return 1;
    if (strcmp(dst, "java/lang/Object") == 0 || strcmp(dst, "Object") == 0) return 1;
    if (strcmp(src, "java/lang/String") == 0 &&
        (strcmp(dst, "java/lang/Object") == 0 || strcmp(dst, "Object") == 0)) return 1;
    int si = class_index(S, src);
    int di = class_index(S, dst);
    if (si >= 0 && di >= 0) return class_is_sub(S, si, di);
    return binary_is_subtype_named(S, src, dst, 0);
}

static int exact_wrapper_name(const char *name) {
    if (!name) return 0;
    AstTypeRef t = ast_ty_object(name);
    return unboxed_type_ref(t).kind != AST_TY_VOID;
}

static void collect_interface_closure(const Sema *S, const char *name,
                                      char out[][256], int *count, int cap,
                                      int depth) {
    if (!name || !out || !count || *count >= cap || depth > 24) return;

    for (int i = 0; i < *count; i++) {
        if (strcmp(out[i], name) == 0) goto walk_super;
    }
    snprintf(out[*count], 256, "%s", name);
    (*count)++;

walk_super: {
    char sup[256];
    if (classpath_super_name(S, name, sup, sizeof(sup)) == 0 &&
        strcmp(sup, "java/lang/Object") != 0 && strcmp(sup, "Object") != 0) {
        collect_interface_closure(S, sup, out, count, cap, depth + 1);
    }
}

    int ci = class_index(S, name);
    if (ci >= 0) {
        const AstClass *k = S->classes[ci].decl;
        if (k) {
            for (int i = 0; i < k->iface_count; i++) {
                if (k->ifaces[i])
                    collect_interface_closure(S, k->ifaces[i], out, count, cap,
                                              depth + 1);
            }
        }
        return;
    }

    uint8_t *data = NULL;
    size_t len = 0;
    if (cp_read_class(S->classpath, name, &data, &len) != 0) return;
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    if (cf_read(data, len, &cf) != 0) {
        free(data);
        return;
    }
    free(data);
    for (uint16_t i = 0; i < cf.interfaces_count; i++) {
        const char *iname =
            cf_utf8(&cf, cf.cp[cf.interfaces[i]].u.class_ref.name_index);
        if (iname)
            collect_interface_closure(S, iname, out, count, cap, depth + 1);
    }
    cf_free(&cf);
}

static const char *common_class_lub(Sema *S, const char *a, const char *b) {
    char cur[256];
    snprintf(cur, sizeof(cur), "%s", a);
    for (int guard = 0; guard < 32 && cur[0]; guard++) {
        if (class_name_is_sub(S, b, cur))
            return sema_intern(S, cur);
        if (strcmp(cur, "java/lang/Object") == 0 || strcmp(cur, "Object") == 0)
            return "java/lang/Object";
        char sup[256];
        if (classpath_super_name(S, cur, sup, sizeof(sup)) != 0)
            return "java/lang/Object";
        snprintf(cur, sizeof(cur), "%s", sup);
    }
    return "java/lang/Object";
}

/* 教学版 JLS 引用 lub：优先取非 Object 的公共类父类型；否则在公共接口闭包中
   取一个确定接口作为擦除代表。完整交叉类型的多个边界仍由 poly 目标类型和
   checkcast 分担，AstTypeRef 暂不保存 intersection 列表。 */
static const char *reference_lub_name(Sema *S, AstTypeRef a, AstTypeRef b) {
    if (a.kind != AST_TY_OBJECT || b.kind != AST_TY_OBJECT || !a.cls || !b.cls)
        return NULL;
    if (class_name_is_sub(S, a.cls, b.cls) || class_name_is_sub(S, b.cls, a.cls))
        return NULL;

    const char *cls = common_class_lub(S, a.cls, b.cls);
    if (cls && strcmp(cls, "java/lang/Object") != 0) return cls;

    char ifaces[64][256];
    int count = 0;
    collect_interface_closure(S, a.cls, ifaces, &count, 64, 0);

    /* 收集两侧共同实现的接口，再过滤掉被另一个公共接口严格继承的候选，
       得到 JLS 意义下的极大特化接口代表（如 PA/PB 同时实现 P1、P2 且
       P2 extends P1 时选 P2，而不是声明顺序里先出现的 P1）。 */
    char common[64][256];
    int common_count = 0;
    for (int i = 0; i < count; i++) {
        if (strcmp(ifaces[i], "java/lang/Object") == 0 ||
            strcmp(ifaces[i], "Object") == 0)
            continue;
        if (!class_name_is_sub(S, b.cls, ifaces[i])) continue;
        int dup = 0;
        for (int k = 0; k < common_count; k++) {
            if (strcmp(common[k], ifaces[i]) == 0) {
                dup = 1;
                break;
            }
        }
        if (!dup && common_count < 64) {
            snprintf(common[common_count], sizeof(common[common_count]), "%s",
                     ifaces[i]);
            common_count++;
        }
    }

    for (int i = 0; i < common_count; i++) {
        int dominated = 0;
        for (int j = 0; j < common_count; j++) {
            if (i == j || strcmp(common[j], common[i]) == 0) continue;
            if (class_name_is_sub(S, common[j], common[i])) {
                dominated = 1;
                break;
            }
        }
        if (!dominated) {
            /* 多个互不可比的极大接口对应交叉类型，AstTypeRef 尚不能保存
               边界列表；沿用取首个极大接口作为擦除代表的保守策略。 */
            return sema_intern(S, common[i]);
        }
    }
    /* 只有 Object 公共边界时沿用旧的宽松 Object 汇合，不额外插入 checkcast。 */
    return NULL;
}

/* 精确包装类都是 final，且父类/接口集合固定；两个无父子/实现关系的包装类型
   不可能通过运行期 checkcast 转换，javac 在编译期直接拒绝。 */
static int reference_cast_possible(const Sema *S, const char *src, const char *dst) {
    if (!src || !dst) return 1;
    if (class_name_is_sub(S, src, dst) || class_name_is_sub(S, dst, src))
        return 1;
    if (exact_wrapper_name(src) || exact_wrapper_name(dst))
        return 0;
    return 1;
}

/* 定义在泛型 Signature 解析辅助函数之后；返回 -1 表示没有参数化签名可判定，
   0/1 分别表示明确不兼容/兼容。 */
static int generic_parameterized_assignable(const Sema *S,
                                            const char *dst_sig,
                                            const char *src_sig);

/* 把 raw/参数化子类沿继承链映射到目标泛型父类型后比较实参。 */
static int generic_view_assignable(const Sema *S, const char *dst_sig,
                                   const char *src_owner,
                                   const char *src_sig);

/* 赋值兼容性（JLS 5.2 的简化版）：窄整数同栈分类互通，支持数值宽化；引用按子类关系。 */
static int ty_assignable(const Sema *S, AstTypeRef dst, AstTypeRef src) {
    /* JLS 装箱上下文：原始类型可装箱到精确包装类型，或装箱后宽化到
       Number/Serializable/Object；int→long→Long 这类宽化后装箱也在此判定。 */
    if (boxed_internal_name(src) && is_box_target(S, dst, src)) return 1;

    /* 拆箱上下文：精确包装类型可转对应原始类型，并允许后续原始宽化。
       必须先于 boolean/int 同槽隔离，否则 Boolean→boolean 会被提前拒绝。 */
    AstTypeRef src_unboxed = unboxed_type_ref(src);
    if (src_unboxed.kind != AST_TY_VOID &&
        (dst.kind == AST_TY_BOOL || numeric_category(dst) >= 0)) {
        if (dst.kind == AST_TY_BOOL)
            return src_unboxed.kind == AST_TY_BOOL;
        if (numeric_category(dst) < 0 || numeric_category(src_unboxed) < 0)
            return 0;
        if (is_int_type(dst) && is_int_type(src_unboxed)) return 1;
        return invocation_numeric_allowed(dst, src_unboxed);
    }

    /* boolean 与 int 虽共享 JVM int 槽，但源码赋值/返回/字段写入不能隐式互通。
       数组元素递归也会经过这里，因此 boolean[] 与 int[] 同样不会被当作协变。 */
    if (dst.kind == AST_TY_BOOL || src.kind == AST_TY_BOOL) {
        return dst.kind == AST_TY_BOOL && src.kind == AST_TY_BOOL;
    }

    if (is_int_type(dst) && is_int_type(src)) return 1;
    if (is_long_type(dst) && is_long_type(src)) return 1;
    if (is_float_type(dst) && is_float_type(src)) return 1;
    if (is_double_type(dst) && is_double_type(src)) return 1;
    int dc = numeric_category(dst);
    int sc = numeric_category(src);
    if (dc >= 0 && sc >= 0 && dc >= sc) return 1;
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT &&
        dst.sig && src.cls) {
        int generic = generic_view_assignable(S, dst.sig, src.cls, src.sig);
        if (generic >= 0) return generic;
    }
    if (ty_same(dst, src)) return 1;
    /* null 字面量（bottom：OBJECT 且 cls==NULL）可赋给任意引用类型 */
    if (src.kind == AST_TY_OBJECT && !src.cls && is_ref_type(dst)) return 1;
    /* 任意引用（含数组、String）可赋给 Object */
    if (is_java_object_type(dst) &&
        (is_ref_type(src) || (src.kind == AST_TY_OBJECT && !src.cls))) {
        return 1;
    }
    /* 数组类型直接实现 Cloneable / java.io.Serializable。 */
    if (ast_ty_is_array(src) && array_interface_target(dst)) return 1;
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT) {
        return class_name_is_sub(S, src.cls, dst.cls);
    }
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_STRING) {
        return class_name_is_sub(S, "java/lang/String", dst.cls);
    }
    /* 引用数组协变：S[] → T[] 当 S <: T */
    if (is_ref_array1(dst) && is_ref_array1(src)) {
        return ty_assignable(S, ref_array1_elem(dst), ref_array1_elem(src));
    }
    if (is_ref_array2(dst) && is_ref_array2(src)) {
        return ty_assignable(S, ref_array2_elem(dst), ref_array2_elem(src));
    }
    if (is_ref_array3(dst) && is_ref_array3(src)) {
        return ty_assignable(S, ref_array3_elem(dst), ref_array3_elem(src));
    }
    return 0;
}

/* JLS 5.3 调用上下文的基本类型宽化矩阵；调用上下文不做窄化转换。
   byte/short/char 虽然在 JVM 上共用 int 槽位，但 byte→char、short→char
   并不是合法的宽化转换。 */
static int invocation_numeric_allowed(AstTypeRef dst, AstTypeRef src) {
    if (numeric_category(dst) < 0 || numeric_category(src) < 0) return 0;
    if (dst.kind == src.kind) return 1;
    switch (src.kind) {
        case AST_TY_BYTE:
            return dst.kind == AST_TY_SHORT || dst.kind == AST_TY_INT ||
                   dst.kind == AST_TY_LONG || dst.kind == AST_TY_FLOAT ||
                   dst.kind == AST_TY_DOUBLE;
        case AST_TY_SHORT:
            return dst.kind == AST_TY_INT || dst.kind == AST_TY_LONG ||
                   dst.kind == AST_TY_FLOAT || dst.kind == AST_TY_DOUBLE;
        case AST_TY_CHAR:
            return dst.kind == AST_TY_INT || dst.kind == AST_TY_LONG ||
                   dst.kind == AST_TY_FLOAT || dst.kind == AST_TY_DOUBLE;
        case AST_TY_INT:
            return dst.kind == AST_TY_LONG || dst.kind == AST_TY_FLOAT ||
                   dst.kind == AST_TY_DOUBLE;
        case AST_TY_LONG:
            return dst.kind == AST_TY_FLOAT || dst.kind == AST_TY_DOUBLE;
        case AST_TY_FLOAT:
            return dst.kind == AST_TY_DOUBLE;
        default:
            return 0;
    }
}

static int invocation_arg_compatible(const Sema *S, AstTypeRef dst, AstTypeRef src) {
    /* JLS 调用上下文不把 boolean 当 int：即使二者在 JVM 上都使用 int 槽，
       true 也不能选择 f(int)，int 也不能选择 f(boolean)。 */
    if (dst.kind == AST_TY_BOOL || src.kind == AST_TY_BOOL) {
        return dst.kind == AST_TY_BOOL && src.kind == AST_TY_BOOL;
    }
    if (numeric_category(dst) >= 0 && numeric_category(src) >= 0) {
        return invocation_numeric_allowed(dst, src);
    }
    return ty_assignable(S, dst, src);
}

/* 数组二进制名（[I / [LFoo; / [[Ljava/lang/String; / [[[I 等）→ AstTypeRef */
static AstTypeRef ast_ty_from_array_binary(Sema *S, const char *bin) {
    if (!bin || bin[0] != '[') return ast_ty_builtin(AST_TY_VOID);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'I' && !bin[4])
        return ast_ty_builtin(AST_TY_INT_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'J' && !bin[4])
        return ast_ty_builtin(AST_TY_LONG_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'F' && !bin[4])
        return ast_ty_builtin(AST_TY_FLOAT_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'D' && !bin[4])
        return ast_ty_builtin(AST_TY_DOUBLE_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'B' && !bin[4])
        return ast_ty_builtin(AST_TY_BYTE_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'C' && !bin[4])
        return ast_ty_builtin(AST_TY_CHAR_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'S' && !bin[4])
        return ast_ty_builtin(AST_TY_SHORT_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' &&
        strncmp(bin + 3, "Ljava/lang/String;", 18) == 0 && !bin[21])
        return ast_ty_builtin(AST_TY_STRING_ARRAY3);
    if (bin[1] == '[' && bin[2] == 'I' && !bin[3]) return ast_ty_builtin(AST_TY_INT_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'J' && !bin[3]) return ast_ty_builtin(AST_TY_LONG_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'F' && !bin[3]) return ast_ty_builtin(AST_TY_FLOAT_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'D' && !bin[3]) return ast_ty_builtin(AST_TY_DOUBLE_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'B' && !bin[3]) return ast_ty_builtin(AST_TY_BYTE_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'C' && !bin[3]) return ast_ty_builtin(AST_TY_CHAR_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'S' && !bin[3]) return ast_ty_builtin(AST_TY_SHORT_ARRAY2);
    if (bin[1] == '[' && strncmp(bin + 2, "Ljava/lang/String;", 18) == 0 && !bin[20])
        return ast_ty_builtin(AST_TY_STRING_ARRAY2);
    if (bin[1] == 'I' && !bin[2]) return ast_ty_builtin(AST_TY_INT_ARRAY);
    if (bin[1] == 'J' && !bin[2]) return ast_ty_builtin(AST_TY_LONG_ARRAY);
    if (bin[1] == 'F' && !bin[2]) return ast_ty_builtin(AST_TY_FLOAT_ARRAY);
    if (bin[1] == 'D' && !bin[2]) return ast_ty_builtin(AST_TY_DOUBLE_ARRAY);
    if (bin[1] == 'B' && !bin[2]) return ast_ty_builtin(AST_TY_BYTE_ARRAY);
    if (bin[1] == 'C' && !bin[2]) return ast_ty_builtin(AST_TY_CHAR_ARRAY);
    if (bin[1] == 'S' && !bin[2]) return ast_ty_builtin(AST_TY_SHORT_ARRAY);
    if (strncmp(bin, "[Ljava/lang/String;", 19) == 0 && !bin[19])
        return ast_ty_builtin(AST_TY_STRING_ARRAY);
    /* [LName; / [[LName; / [[[LName; */
    int dims = 1;
    const char *p = bin + 1;
    while (*p == '[') { dims++; p++; }
    if (dims > 3) return ast_ty_builtin(AST_TY_VOID);
    if (*p == 'L') {
        const char *end = strchr(p, ';');
        if (end && end > p + 1) {
            size_t n = (size_t)(end - p - 1);
            char name[256];
            if (n >= sizeof(name)) return ast_ty_builtin(AST_TY_VOID);
            memcpy(name, p + 1, n);
            name[n] = 0;
            const char *interned = S ? sema_intern(S, name) : NULL;
            if (!interned) return ast_ty_builtin(AST_TY_VOID);
            if (strcmp(interned, "java/lang/String") == 0) {
                if (dims >= 3) return ast_ty_builtin(AST_TY_STRING_ARRAY3);
                if (dims >= 2) return ast_ty_builtin(AST_TY_STRING_ARRAY2);
                return ast_ty_builtin(AST_TY_STRING_ARRAY);
            }
            return ast_ty_ref_array(interned, dims >= 3 ? 3 : (dims >= 2 ? 1 : 0));
        }
    }
    return ast_ty_builtin(AST_TY_VOID);
}

static AstTypeRef ast_ty_from_binary(Sema *S, const char *bin) {
    if (bin && strcmp(bin, "java/lang/String") == 0)
        return ast_ty_builtin(AST_TY_STRING);
    if (bin && bin[0] == '[') {
        AstTypeRef a = ast_ty_from_array_binary(S, bin);
        if (a.kind != AST_TY_VOID) return a;
    }
    return ast_ty_object(bin);
}

/* AstTypeRef 数组 → JVM 数组描述符（[I / [LL...; / [[Ljava/lang/String; 等）。 */
static int ast_array_descriptor(AstTypeRef t, char *out, size_t cap) {
    int dims = 0;
    const char *prim = NULL;
    const char *cls = NULL;
    switch (t.kind) {
        case AST_TY_INT_ARRAY: dims = 1; prim = "I"; break;
        case AST_TY_BYTE_ARRAY: dims = 1; prim = "B"; break;
        case AST_TY_CHAR_ARRAY: dims = 1; prim = "C"; break;
        case AST_TY_SHORT_ARRAY: dims = 1; prim = "S"; break;
        case AST_TY_LONG_ARRAY: dims = 1; prim = "J"; break;
        case AST_TY_FLOAT_ARRAY: dims = 1; prim = "F"; break;
        case AST_TY_DOUBLE_ARRAY: dims = 1; prim = "D"; break;
        case AST_TY_INT_ARRAY2: dims = 2; prim = "I"; break;
        case AST_TY_BYTE_ARRAY2: dims = 2; prim = "B"; break;
        case AST_TY_CHAR_ARRAY2: dims = 2; prim = "C"; break;
        case AST_TY_SHORT_ARRAY2: dims = 2; prim = "S"; break;
        case AST_TY_LONG_ARRAY2: dims = 2; prim = "J"; break;
        case AST_TY_FLOAT_ARRAY2: dims = 2; prim = "F"; break;
        case AST_TY_DOUBLE_ARRAY2: dims = 2; prim = "D"; break;
        case AST_TY_INT_ARRAY3: dims = 3; prim = "I"; break;
        case AST_TY_BYTE_ARRAY3: dims = 3; prim = "B"; break;
        case AST_TY_CHAR_ARRAY3: dims = 3; prim = "C"; break;
        case AST_TY_SHORT_ARRAY3: dims = 3; prim = "S"; break;
        case AST_TY_LONG_ARRAY3: dims = 3; prim = "J"; break;
        case AST_TY_FLOAT_ARRAY3: dims = 3; prim = "F"; break;
        case AST_TY_DOUBLE_ARRAY3: dims = 3; prim = "D"; break;
        case AST_TY_STRING_ARRAY: dims = 1; cls = "java/lang/String"; break;
        case AST_TY_STRING_ARRAY2: dims = 2; cls = "java/lang/String"; break;
        case AST_TY_STRING_ARRAY3: dims = 3; cls = "java/lang/String"; break;
        case AST_TY_REF_ARRAY: dims = 1; cls = t.cls; break;
        case AST_TY_REF_ARRAY2: dims = 2; cls = t.cls; break;
        case AST_TY_REF_ARRAY3: dims = 3; cls = t.cls; break;
        default: return -1;
    }
    char comp[512];
    if (prim) {
        snprintf(comp, sizeof(comp), "%s", prim);
    } else if (cls && cls[0]) {
        if (cls[0] == '[')
            snprintf(comp, sizeof(comp), "%s", cls);
        else
            snprintf(comp, sizeof(comp), "L%s;", cls);
    } else {
        return -1;
    }
    if ((size_t)dims + strlen(comp) + 1 > cap) return -1;
    size_t k = 0;
    for (int i = 0; i < dims; i++) out[k++] = '[';
    memcpy(out + k, comp, strlen(comp) + 1);
    return 0;
}

static int array_lub_descriptor(Sema *S, const char *da, const char *db,
                                char *out, size_t cap);

/* 计算数组一层组件的 lub 描述符：引用组件递归求 lub；两个组件若本身
   是数组，递归没有更具体数组超类型时仍可把组件退为 Object；组件是
   原始类型且不相等时说明不存在公共数组超类型，返回 -1。 */
static int array_component_lub_descriptor(Sema *S, const char *ca,
                                          const char *cb, char *out,
                                          size_t cap) {
    if (strcmp(ca, cb) == 0) {
        if (strlen(ca) + 1 > cap) return -1;
        snprintf(out, cap, "%s", ca);
        return 0;
    }
    int a_arr = ca[0] == '[';
    int b_arr = cb[0] == '[';
    int a_obj = ca[0] == 'L';
    int b_obj = cb[0] == 'L';
    if (!(a_arr || a_obj) || !(b_arr || b_obj)) return -1;
    if (a_arr && b_arr) {
        if (array_lub_descriptor(S, ca, cb, out, cap) == 0) return 0;
        if (snprintf(out, cap, "Ljava/lang/Object;") >= (int)cap) return -1;
        return 0;
    }
    if (a_arr != b_arr) {
        if (snprintf(out, cap, "Ljava/lang/Object;") >= (int)cap) return -1;
        return 0;
    }
    char na[256], nb[256];
    size_t la = strlen(ca), lb = strlen(cb);
    if (la < 3 || lb < 3 || la - 2 >= sizeof(na) || lb - 2 >= sizeof(nb))
        return -1;
    memcpy(na, ca + 1, la - 2);
    na[la - 2] = 0;
    memcpy(nb, cb + 1, lb - 2);
    nb[lb - 2] = 0;
    const char *lub = NULL;
    if (class_name_is_sub(S, na, nb))
        lub = nb;
    else if (class_name_is_sub(S, nb, na))
        lub = na;
    else
        lub = reference_lub_name(S, ast_ty_object(na), ast_ty_object(nb));
    if (!lub) lub = "java/lang/Object";
    if (snprintf(out, cap, "L%s;", lub) >= (int)cap) return -1;
    return 0;
}

/* 两个数组类型的 lub 描述符；-1 表示除 Object/Cloneable/Serializable 外
   没有公共数组类型（例如 int[] 与 long[]、int[][] 与 int[]）。 */
static int array_lub_descriptor(Sema *S, const char *da, const char *db,
                                char *out, size_t cap) {
    if (!da || !db || da[0] != '[' || db[0] != '[') return -1;
    if (strcmp(da, db) == 0) {
        if (strlen(da) + 1 > cap) return -1;
        snprintf(out, cap, "%s", da);
        return 0;
    }
    char comp[512];
    if (array_component_lub_descriptor(S, da + 1, db + 1, comp,
                                       sizeof(comp)) != 0)
        return -1;
    if (strlen(comp) + 2 > cap) return -1;
    snprintf(out, cap, "[%s", comp);
    return 0;
}

/* 完整引用 lub：对象/字符串走公共类/极大特化接口；数组按组件递归构造
   covariant 数组类型，无法形成公共数组类型时回退 java/lang/Object。 */
static AstTypeRef reference_lub_type(Sema *S, AstTypeRef a, AstTypeRef b) {
    if (ty_same(a, b)) return a;
    int a_arr = ast_ty_is_array(a);
    int b_arr = ast_ty_is_array(b);
    if (a_arr && b_arr) {
        char da[512], db[512], desc[600];
        if (ast_array_descriptor(a, da, sizeof(da)) == 0 &&
            ast_array_descriptor(b, db, sizeof(db)) == 0 &&
            array_lub_descriptor(S, da, db, desc, sizeof(desc)) == 0) {
            AstTypeRef r = ast_ty_from_array_binary(S, desc);
            if (r.kind != AST_TY_VOID) return r;
        }
        return ast_ty_object("java/lang/Object");
    }
    if (a_arr || b_arr) {
        if (ty_assignable(S, a, b)) return a;
        if (ty_assignable(S, b, a)) return b;
        return ast_ty_object("java/lang/Object");
    }
    if (ty_assignable(S, a, b)) return a;
    if (ty_assignable(S, b, a)) return b;
    const char *na = (a.kind == AST_TY_STRING) ? "java/lang/String"
                     : (a.kind == AST_TY_OBJECT ? a.cls : NULL);
    const char *nb = (b.kind == AST_TY_STRING) ? "java/lang/String"
                     : (b.kind == AST_TY_OBJECT ? b.cls : NULL);
    if (!na || !nb) return ast_ty_object("java/lang/Object");
    const char *lub =
        reference_lub_name(S, ast_ty_object(na), ast_ty_object(nb));
    return ast_ty_object(lub ? lub : "java/lang/Object");
}

/* 把源码类型名规范成二进制类名，写入 *out（malloc） */
static int resolve_binary_type_name(Sema *S, const char *src, int line, int col,
                                    char **out) {
    const char *bin = NULL;
    if (!src) {
        fail_at(S, line, col, "missing type name");
        return -1;
    }
    /* 数组：parser 已写成 JVM 二进制名 */
    if (src[0] == '[') {
        if (ast_ty_from_array_binary(S, src).kind == AST_TY_VOID) {
            fail_at(S, line, col, "unsupported array type");
            return -1;
        }
        bin = src;
    } else if (strcmp(src, "String") == 0) bin = "java/lang/String";
    else if (strcmp(src, "Object") == 0) bin = "java/lang/Object";
    else {
        int ci = class_index(S, src);
        if (ci >= 0) bin = S->classes[ci].decl->name;
        else {
            if (!cp_has_class(S->classpath, src)) {
                char msg[160];
                snprintf(msg, sizeof(msg), "unknown type '%s'", src);
                fail_at(S, line, col, msg);
                return -1;
            }
            bin = src;
        }
    }
    *out = dup_text(bin);
    if (!*out) {
        fail_at(S, line, col, "out of memory");
        return -1;
    }
    return 0;
}

static const char *ty_desc(AstTypeRef t, char *buf, size_t cap) {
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

/* 在 lambda 的捕获表里登记一项；同名只记一次。返回 0 成功。 */
static int lambda_add_capture(AstExpr *lam, const char *name, AstTypeRef type) {
    if (!lam || lam->kind != AST_EX_LAMBDA || !name) return 0;
    for (int i = 0; i < lam->u.lambda.cap_count; i++) {
        if (strcmp(lam->u.lambda.cap_names[i], name) == 0) {
            lam->u.lambda.cap_types[i] = type;
            return 0;
        }
    }
    int n = lam->u.lambda.cap_count;
    char **names = realloc(lam->u.lambda.cap_names,
                           (size_t)(n + 1) * sizeof(*names));
    if (!names) return -1;
    lam->u.lambda.cap_names = names;
    AstTypeRef *types = realloc(lam->u.lambda.cap_types,
                                (size_t)(n + 1) * sizeof(*types));
    if (!types) return -1;
    lam->u.lambda.cap_types = types;
    char *copy = dup_text(name);
    if (!copy) return -1;
    lam->u.lambda.cap_names[n] = copy;
    lam->u.lambda.cap_types[n] = type;
    lam->u.lambda.cap_count = n + 1;
    lam->u.lambda.cap_cap = n + 1;
    return 0;
}

static int uid_is_mutated(const Sema *S, int uid) {
    for (int i = 0; i < S->mutated_count; i++) {
        if (S->mutated_uids[i] == uid) return 1;
    }
    return 0;
}

static void note_local_assign(Sema *S, int idx) {
    if (!S || idx < 0 || idx >= S->locals.count) return;
    if (S->locals.names[idx] && strcmp(S->locals.names[idx], "this") == 0) return;
    int uid = S->locals.uids[idx];
    if (uid_is_mutated(S, uid)) return;
    if (S->mutated_count >= S->mutated_cap) {
        int cap = S->mutated_cap ? S->mutated_cap * 2 : 8;
        int *tmp = realloc(S->mutated_uids, (size_t)cap * sizeof(*tmp));
        if (!tmp) return;
        S->mutated_uids = tmp;
        S->mutated_cap = cap;
    }
    S->mutated_uids[S->mutated_count++] = uid;
}

/* 登记一处对局部的捕获，方法 resolve 结束后再对照赋值做 effectively final。 */
static void note_efinal_capture(Sema *S, int idx, AstExpr *site) {
    if (!S || !site || idx < 0 || idx >= S->locals.count) return;
    if (S->locals.names[idx] && strcmp(S->locals.names[idx], "this") == 0) return;
    if (S->efinal_count >= S->efinal_cap) {
        int cap = S->efinal_cap ? S->efinal_cap * 2 : 8;
        EfinalCap *tmp = realloc(S->efinal_caps, (size_t)cap * sizeof(*tmp));
        if (!tmp) return;
        S->efinal_caps = tmp;
        S->efinal_cap = cap;
    }
    S->efinal_caps[S->efinal_count].site = site;
    S->efinal_caps[S->efinal_count].uid = S->locals.uids[idx];
    S->efinal_count++;
}

static int check_efinal_captures(Sema *S) {
    for (int i = 0; i < S->efinal_count; i++) {
        EfinalCap *c = &S->efinal_caps[i];
        if (!uid_is_mutated(S, c->uid)) continue;
        const char *msg =
            (c->site && c->site->kind == AST_EX_METHOD_REF)
                ? "local variables referenced from a method reference must be final or effectively final"
                : "local variables referenced from a lambda expression must be final or effectively final";
        fail_at(S, c->site ? c->site->line : 1, c->site ? c->site->col : 1, msg);
        return -1;
    }
    return 0;
}

/* 名字解析到局部槽 idx 后，把它记进所有「看不到该槽」的外围 lambda。
   idx 属于某一层 lambda 的形参时，更外层不需要捕获它。 */
static void lambda_note_local(Sema *S, int idx) {
    if (idx < 0) return;
    for (int d = S->lambda_depth - 1; d >= 0; d--) {
        if (idx >= S->lambdas[d].base_count) break;
        if (lambda_add_capture(S->lambdas[d].node, S->locals.names[idx],
                               S->locals.types[idx]) != 0) {
            S->failed = 1;
            return;
        }
        note_efinal_capture(S, idx, S->lambdas[d].node);
    }
}

/* 隐式使用 this（实例字段、实例方法、super）：记进 lambda 捕获表。 */
static void lambda_note_this(Sema *S) {
    if (S->lambda_depth == 0) return;
    int idx = locals_find(&S->locals, "this");
    if (idx >= 0) lambda_note_local(S, idx);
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
        int *uids = realloc(l->uids, (size_t)cap * sizeof(*uids));
        if (!uids) { fail_at(S, line, col, "out of memory"); return -1; }
        l->uids = uids;
        int *finals = realloc(l->finals, (size_t)cap * sizeof(*finals));
        if (!finals) { fail_at(S, line, col, "out of memory"); return -1; }
        l->finals = finals;
        int *const_kind = realloc(l->const_kind,
                                  (size_t)cap * sizeof(*const_kind));
        if (!const_kind) { fail_at(S, line, col, "out of memory"); return -1; }
        l->const_kind = const_kind;
        int32_t *const_values = realloc(l->const_values,
                                        (size_t)cap * sizeof(*const_values));
        if (!const_values) { fail_at(S, line, col, "out of memory"); return -1; }
        l->const_values = const_values;
        int64_t *const_long_values = realloc(l->const_long_values,
                                             (size_t)cap * sizeof(*const_long_values));
        if (!const_long_values) { fail_at(S, line, col, "out of memory"); return -1; }
        l->const_long_values = const_long_values;
        l->cap = cap;
    }
    l->names[l->count] = (char *)name; /* 借用 AST 中的名字，不负责释放 */
    l->types[l->count] = type;
    l->uids[l->count] = S->next_local_uid++;
    l->finals[l->count] = 0;
    l->const_kind[l->count] = CONST_NONE;
    l->const_values[l->count] = 0;
    l->const_long_values[l->count] = 0;
    l->count++;
    return l->count - 1;
}

static void efinal_reset(Sema *S) {
    S->next_local_uid = 1;
    S->mutated_count = 0;
    S->efinal_count = 0;
}

static void locals_reset(Sema *S) {
    S->locals.count = 0;
    S->mark_count = 0;
}

static void locals_free(Sema *S) {
    free(S->locals.names);
    free(S->locals.types);
    free(S->locals.uids);
    free(S->locals.finals);
    free(S->locals.const_kind);
    free(S->locals.const_values);
    free(S->locals.const_long_values);
    free(S->const_fields);
    free(S->const_field_status);
    free(S->const_field_kind);
    free(S->const_field_values);
    free(S->const_field_long_values);
    free(S->marks);
    free(S->mutated_uids);
    free(S->efinal_caps);
    free((void *)S->final_written);
    memset(&S->locals, 0, sizeof(S->locals));
    S->marks = NULL;
    S->mark_count = 0;
    S->mark_cap = 0;
    S->mutated_uids = NULL;
    S->mutated_count = 0;
    S->mutated_cap = 0;
    S->efinal_caps = NULL;
    S->efinal_count = 0;
    S->efinal_cap = 0;
    S->final_written = NULL;
    S->final_written_count = 0;
    S->final_written_cap = 0;
    S->next_local_uid = 0;
    /* S->scratch 的生命周期延续到 lower 结束；成功时移交 AstProgram，
       失败时由 sema_analyze 统一释放。 */
}

/* ---------- 成员查找（类继承链 + 接口图） ---------- */

static int field_lookup_walk(const Sema *S, int ci, const char *name,
                             FieldRef *out, int depth) {
    if (ci < 0 || depth > 32) return 0;
    const ClassInfo *info = &S->classes[ci];
    const AstClass *cl = info->decl;
    for (int i = 0; i < cl->field_count; i++) {
        if (cl->fields[i].name && strcmp(cl->fields[i].name, name) == 0) {
            if (out) {
                out->field = &cl->fields[i];
                out->owner = cl;
            }
            return 1;
        }
    }
    if (field_lookup_walk(S, info->super, name, out, depth + 1)) return 1;
    /* 接口常量（public static final）会被实现类继承（JLS 8.5） */
    for (int k = 0; k < info->iface_count; k++) {
        if (field_lookup_walk(S, info->ifaces[k], name, out, depth + 1)) return 1;
    }
    return 0;
}

/* 字段查找：本类 → 父类链 → 父接口图 */
static int field_lookup(const Sema *S, const char *cls_name, const char *name,
                        FieldRef *out) {
    return field_lookup_walk(S, class_index(S, cls_name), name, out, 0);
}

/* JLS 常量变量的整数/long/boolean 子集：static final 字段，且声明初始化式
   本身是编译期常量表达式。求值结果按 AstField 指针缓存，并拦截循环常量引用。 */
static int static_field_const_value(Sema *S, const char *owner,
                                    const char *name, ConstValue *out) {
    FieldRef fr;
    int idx = -1;
    ConstValue cv;
    int ok;
    ConstKind stored;

    if (!owner || !name || !out) return 0;
    if (!field_lookup(S, owner, name, &fr)) return 0;
    if (!fr.field->is_static || !fr.field->is_final || !fr.field->init) {
        return 0;
    }
    if (fr.field->type.kind == AST_TY_LONG) stored = CONST_LONG;
    else if (fr.field->type.kind == AST_TY_BOOL) stored = CONST_BOOL;
    else if (is_integral_type(fr.field->type)) stored = CONST_INT;
    else return 0;

    for (int i = 0; i < S->const_field_count; i++) {
        if (S->const_fields[i] == fr.field) {
            idx = i;
            break;
        }
    }
    if (idx >= 0) {
        if (S->const_field_status[idx] == 2) {
            out->kind = (ConstKind)S->const_field_kind[idx];
            out->i = S->const_field_values[idx];
            out->l = S->const_field_long_values[idx];
            return 1;
        }
        return 0; /* 求值中（循环）或已判定为非常量 */
    }

    if (S->const_field_count >= S->const_field_cap) {
        int cap = S->const_field_cap ? S->const_field_cap * 2 : 8;
        const AstField **fields = realloc(S->const_fields,
                                          (size_t)cap * sizeof(*fields));
        unsigned char *status = realloc(S->const_field_status,
                                        (size_t)cap * sizeof(*status));
        unsigned char *kind = realloc(S->const_field_kind,
                                       (size_t)cap * sizeof(*kind));
        int32_t *values = realloc(S->const_field_values,
                                  (size_t)cap * sizeof(*values));
        int64_t *long_values = realloc(S->const_field_long_values,
                                      (size_t)cap * sizeof(*long_values));
        if (!fields || !status || !kind || !values || !long_values) {
            free(fields);
            free(status);
            free(kind);
            free(values);
            free(long_values);
            fail_at(S, fr.field->line, fr.field->col, "out of memory");
            return 0;
        }
        S->const_fields = fields;
        S->const_field_status = status;
        S->const_field_kind = kind;
        S->const_field_values = values;
        S->const_field_long_values = long_values;
        S->const_field_cap = cap;
    }

    idx = S->const_field_count++;
    S->const_fields[idx] = fr.field;
    S->const_field_status[idx] = 1;
    S->const_field_kind[idx] = CONST_NONE;
    S->const_field_values[idx] = 0;
    S->const_field_long_values[idx] = 0;

    /* 字段初始化式中的简单名按声明类解析，而不是触发查询的子类。 */
    const AstClass *saved_cls = S->cls;
    S->cls = fr.owner;
    ok = sema_const_value(S, fr.field->init, &cv);
    S->cls = saved_cls;

    if (ok) {
        if (stored == CONST_LONG) {
            int64_t l;
            ok = const_to_long(&cv, &l);
            if (ok) { cv.kind = CONST_LONG; cv.l = l; }
        } else if (cv.kind != stored) {
            ok = 0;
        }
    }

    S->const_field_status[idx] = (unsigned char)(ok ? 2 : 3);
    if (ok) {
        S->const_field_kind[idx] = (unsigned char)cv.kind;
        S->const_field_values[idx] = cv.i;
        S->const_field_long_values[idx] = cv.l;
        *out = cv;
    }
    return ok;
}

/* final 字段写检查（JLS 8.3.1.2 / 8.8 / 12.4.2 / 12.5）：
   - static final 只能在 <clinit>（本实现即声明处初始化）里赋值；
   - 实例 final 只能在「声明该字段的类」自己的构造器里赋值（子类不能写
     父类的 final，super 构造器已经赋过）；
   - 声明处已有初始化表达式、或本方法已赋过一次，都算二次赋值。
   本工程没有用户可写的 <clinit>/实例初始化块；blank final「每个构造器
   必须赋值」的确定赋值分析未做，未赋值时保持默认零值（见 README 差异）。 */
static int check_final_field_write(Sema *S, int line, int col, const FieldRef *fr) {
    const AstField *f = fr->field;
    if (!f || !f->is_final) return 0;

    const char *mname = S->method ? S->method->name : NULL;
    int in_ctor = S->method && S->method->is_ctor;
    int in_clinit = mname && strcmp(mname, "<clinit>") == 0;

    if (f->is_static) {
        if (!in_clinit) {
            fail_at(S, line, col, "cannot assign a value to final variable");
            return -1;
        }
    } else if (!in_ctor || fr->owner != S->cls) {
        fail_at(S, line, col, "cannot assign a value to final variable");
        return -1;
    }

    if (f->init) {
        fail_at(S, line, col, "variable might already have been assigned");
        return -1;
    }
    for (int i = 0; i < S->final_written_count; i++) {
        if (S->final_written[i] == f) {
            fail_at(S, line, col, "variable might already have been assigned");
            return -1;
        }
    }
    if (S->final_written_count >= S->final_written_cap) {
        int cap = S->final_written_cap ? S->final_written_cap * 2 : 8;
        const AstField **tmp =
            realloc(S->final_written, (size_t)cap * sizeof(*tmp));
        if (!tmp) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        S->final_written = tmp;
        S->final_written_cap = cap;
    }
    S->final_written[S->final_written_count++] = f;
    return 0;
}

static int is_poly_expr(const AstExpr *e) {
    return e && (e->kind == AST_EX_LAMBDA || e->kind == AST_EX_METHOD_REF);
}

/* 方法重载选择前，条件表达式先保留为 poly：其独立 lub 可能不是调用目标，
   例如两个实现类共同实现目标接口，但自然公共父类是另一个类型。 */
static int is_deferred_cond_arg(const AstExpr *e) {
    return e && e->kind == AST_EX_COND && e->ty.kind == AST_TY_VOID;
}

static int cond_branches_applicable(const Sema *S, AstTypeRef dst,
                                    const AstExpr *e);

static int prepared_cond_branch_applicable(const Sema *S, AstTypeRef dst,
                                           const AstExpr *branch) {
    if (!branch) return 0;
    if (branch->kind == AST_EX_COND) {
        if (is_deferred_cond_arg(branch))
            return cond_branches_applicable(S, dst, branch);
    }
    /* 分支内仍是未给定目标的 lambda/方法引用/嵌套条件时，沿用 poly 的乐观策略，
       选定外层方法后再做完整检查。 */
    if (branch->ty.kind == AST_TY_VOID) return 1;
    return invocation_arg_compatible(S, dst, branch->ty);
}

static int cond_branches_applicable(const Sema *S, AstTypeRef dst,
                                    const AstExpr *e) {
    if (!e || e->kind != AST_EX_COND) return 0;
    return prepared_cond_branch_applicable(S, dst, e->u.cond.then_expr) &&
           prepared_cond_branch_applicable(S, dst, e->u.cond.else_expr);
}

/* 实参能否精确匹配形参表（个数相同；varargs 末参可为数组整体传入） */
static int params_applicable(const Sema *S, const AstMethod *m, AstExpr **args,
                             int argc) {
    if (m->param_count != argc) return 0;
    for (int i = 0; i < argc; i++) {
        if (!args[i]) return 0;
        /* 尚未确定目标类型的 lambda / 方法引用：先按「可适用」处理，
           选定方法后由 check_args_against 用形参类型补全 */
        if (is_poly_expr(args[i]) && args[i]->ty.kind == AST_TY_VOID) continue;
        if (is_deferred_cond_arg(args[i])) {
            if (!cond_branches_applicable(S, m->params[i].type, args[i])) return 0;
            continue;
        }
        if (!invocation_arg_compatible(S, m->params[i].type, args[i]->ty)) return 0;
    }
    return 1;
}

/* varargs 打包适用：固定前缀 + 尾部元素可赋给组件类型（精确数组匹配不算打包） */
static int params_applicable_varargs_pack(const Sema *S, const AstMethod *m,
                                          AstExpr **args, int argc) {
    if (!m->is_varargs || m->param_count < 1) return 0;
    int fixed = m->param_count - 1;
    if (argc < fixed) return 0;
    for (int i = 0; i < fixed; i++) {
        if (!args[i]) return 0;
        if (is_poly_expr(args[i]) && args[i]->ty.kind == AST_TY_VOID) continue;
        if (is_deferred_cond_arg(args[i])) {
            if (!cond_branches_applicable(S, m->params[i].type, args[i])) return 0;
            continue;
        }
        if (!invocation_arg_compatible(S, m->params[i].type, args[i]->ty)) return 0;
    }
    AstTypeRef arr = m->params[fixed].type;
    if (argc == m->param_count && args[fixed] &&
        invocation_arg_compatible(S, arr, args[fixed]->ty)) {
        return 0; /* 应由精确匹配吃掉 */
    }
    AstTypeRef elem = ast_ty_element(arr);
    if (elem.kind == AST_TY_VOID) return 0;
    for (int i = fixed; i < argc; i++) {
        if (!args[i]) return 0;
        if (is_poly_expr(args[i]) && args[i]->ty.kind == AST_TY_VOID) continue;
        if (is_deferred_cond_arg(args[i])) {
            if (!cond_branches_applicable(S, elem, args[i])) return 0;
            continue;
        }
        if (!invocation_arg_compatible(S, elem, args[i]->ty)) return 0;
    }
    return 1;
}

/* 方法查找：精确适用 > varargs 打包 > 参数个数相同 > 仅同名。
   同类多个 LOOK_EXACT 候选时取声明顺序第一个（教学简化，不做最具体）。 */
enum { LOOK_EXACT = 0, LOOK_VARARGS = 1, LOOK_ARITY = 2, LOOK_ANY = 3 };

/* 类型图上的深度优先查找：先本类型，再父类，最后父接口。
   与 JVMS 5.4.3.3 / 5.4.3.4 的顺序一致——类层次优先于接口。 */
static int lookup_walk(const Sema *S, int ci, const char *name, AstExpr **args,
                       int argc, int mode, MethodRef *out, int depth) {
    if (ci < 0 || depth > 32) return 0;
    const ClassInfo *info = &S->classes[ci];
    const AstClass *cl = info->decl;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (!m->name || strcmp(m->name, name) != 0) continue;
        if (m->is_ctor) continue;
        int hit;
        if (mode == LOOK_EXACT) hit = params_applicable(S, m, args, argc);
        else if (mode == LOOK_VARARGS)
            hit = params_applicable_varargs_pack(S, m, args, argc);
        else if (mode == LOOK_ARITY) hit = (m->param_count == argc);
        else hit = 1;
        if (hit) {
            if (out) {
                out->method = m;
                out->owner = cl;
            }
            return 1;
        }
    }
    if (lookup_walk(S, info->super, name, args, argc, mode, out, depth + 1)) {
        return 1;
    }
    for (int k = 0; k < info->iface_count; k++) {
        if (lookup_walk(S, info->ifaces[k], name, args, argc, mode, out,
                        depth + 1)) {
            return 1;
        }
    }
    return 0;
}

/* 沿 super 链与父接口图查同名方法（JVMS 5.4.3.3 + 5.4.3.4）。 */
static int method_lookup(const Sema *S, const char *cls_name, const char *name,
                         AstExpr **args, int argc, MethodRef *out) {
    int ci = class_index(S, cls_name);
    if (ci < 0) return 0;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        if (lookup_walk(S, ci, name, args, argc, mode, out, 0)) return 1;
    }
    return 0;
}

/* 松散 varargs 调用需要把从末参数起的实参包装成数组。精确数组实参不打包。 */
static int varargs_pack_start(const Sema *S, const AstMethod *m,
                              AstExpr **args, int argc, AstTypeRef *elem) {
    if (elem) *elem = ast_ty_builtin(AST_TY_VOID);
    if (!m || !m->is_varargs || m->param_count < 1) return -1;
    if (params_applicable(S, m, args, argc)) return -1;
    if (!params_applicable_varargs_pack(S, m, args, argc)) return -1;
    if (elem) *elem = ast_ty_element(m->params[m->param_count - 1].type);
    return m->param_count - 1;
}

static void call_set_varargs_pack(const Sema *S, AstExpr *e, const AstMethod *m) {
    AstTypeRef elem;
    e->u.call.varargs_pack_from =
        varargs_pack_start(S, m, e->u.call.args, e->u.call.arg_count, &elem);
    e->u.call.varargs_elem = elem;
}

/* 只在接口图里查方法：起点是指名的接口 I，走到它的父接口为止。
   接口的 super 恒为 -1，所以 lookup_walk 天然只沿父接口图走。
   用于 I.super.m() 的方法解析（JLS 15.12.1）。 */
static int iface_method_lookup(const Sema *S, int ii, const char *name,
                               AstExpr **args, int argc, MethodRef *out) {
    if (ii < 0) return 0;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        if (lookup_walk(S, ii, name, args, argc, mode, out, 0)) return 1;
    }
    return 0;
}

/* 构造器不参与继承（JLS 8.8）：只在指定类自己的 <init> 里挑，选择规则同 method_lookup。 */
static int ctor_lookup(const Sema *S, const char *cls_name, AstExpr **args,
                       int argc, MethodRef *out) {
    int ci = class_index(S, cls_name);
    if (ci < 0) return 0;
    const AstClass *cl = S->classes[ci].decl;
    int fallback = -1;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (!m->is_ctor) continue;
        if (params_applicable(S, m, args, argc)) {
            if (out) {
                out->method = m;
                out->owner = cl;
            }
            return 1;
        }
        if (fallback < 0 || cl->methods[fallback].param_count != argc) {
            if (fallback < 0 || m->param_count == argc) fallback = i;
        }
    }
    if (fallback >= 0) {
        if (out) {
            out->method = &cl->methods[fallback];
            out->owner = cl;
        }
        return 1;
    }
    return 0;
}

/* 记下一个直接父接口 */
static int add_class_iface(Sema *S, int ci, int ii) {
    ClassInfo *info = &S->classes[ci];
    if (info->iface_count >= info->ifaces_cap) {
        int cap = info->ifaces_cap ? info->ifaces_cap * 2 : 4;
        int *tmp = realloc(info->ifaces, (size_t)cap * sizeof(*tmp));
        if (!tmp) return -1;
        info->ifaces = tmp;
        info->ifaces_cap = cap;
    }
    info->ifaces[info->iface_count++] = ii;
    return 0;
}

/* from 能否沿 super / 父接口走到 target（环检测用） */
static int type_reaches(const Sema *S, int from, int target, int depth) {
    if (from < 0 || depth > S->class_count + 2) return 0;
    if (from == target) return 1;
    const ClassInfo *ci = &S->classes[from];
    if (ci->super >= 0 && type_reaches(S, ci->super, target, depth + 1)) return 1;
    for (int k = 0; k < ci->iface_count; k++) {
        if (type_reaches(S, ci->ifaces[k], target, depth + 1)) return 1;
    }
    return 0;
}

static int check_class_table(Sema *S, AstProgram *program) {
    /* 第一遍：解析父类与父接口 */
    for (int i = 0; i < program->class_count; i++) {
        AstClass *cl = &program->classes[i];
        S->classes[i].super = -1;
        if (cl->super_name) {
            int si = class_index(S, cl->super_name);
            if (si < 0) {
                /* 允许继承 classpath 上的类（例如后续的 java/lang/Exception） */
                if (!cp_has_class(S->classpath, cl->super_name)) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "unknown superclass '%s'", cl->super_name);
                    fail_at(S, cl->line, cl->col, msg);
                    return -1;
                }
                S->classes[i].super = -1;
            } else if (si == i) {
                fail_at(S, cl->line, cl->col, "class cannot extend itself");
                return -1;
            } else if (S->classes[si].decl->is_interface) {
                fail_at(S, cl->line, cl->col, "no interface expected here");
                return -1;
            } else {
                S->classes[i].super = si;
            }
        }
        for (int k = 0; k < cl->iface_count; k++) {
            int ii = class_index(S, cl->ifaces[k]);
            if (ii < 0) {
                /* 允许实现 classpath 上的外部接口。当前 ClassInfo 层次表只保存本编译
                   单元内的类型下标；外部接口的方法解析在调用点按 .class 完成。 */
                int external_iface = classpath_is_interface(S, cl->ifaces[k]);
                if (external_iface < 0) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "unknown interface '%s'", cl->ifaces[k]);
                    fail_at(S, cl->line, cl->col, msg);
                    return -1;
                }
                if (!external_iface) {
                    fail_at(S, cl->line, cl->col, "interface expected here");
                    return -1;
                }
                continue;
            }
            if (!S->classes[ii].decl->is_interface) {
                fail_at(S, cl->line, cl->col, "interface expected here");
                return -1;
            }
            if (add_class_iface(S, i, ii) != 0) {
                fail_at(S, cl->line, cl->col, "out of memory");
                return -1;
            }
        }
    }
    /* 环检测：类继承链、接口扩展图、以及跨两者的环（C implements C） */
    for (int i = 0; i < program->class_count; i++) {
        const ClassInfo *ci = &S->classes[i];
        int cyclic = 0;
        if (ci->super >= 0 && type_reaches(S, ci->super, i, 0)) cyclic = 1;
        for (int k = 0; k < ci->iface_count && !cyclic; k++) {
            if (type_reaches(S, ci->ifaces[k], i, 0)) cyclic = 1;
        }
        if (cyclic) {
            char msg[192];
            snprintf(msg, sizeof(msg), "cyclic inheritance involving %s",
                     program->classes[i].name);
            fail_at(S, program->classes[i].line, program->classes[i].col, msg);
            return -1;
        }
    }
    return 0;
}

/* ---------- 抽象方法与接口实现 ---------- */

static const char *ty_display(AstTypeRef t) {
    switch (t.kind) {
        case AST_TY_INT: return "int";
        case AST_TY_LONG: return "long";
        case AST_TY_FLOAT: return "float";
        case AST_TY_DOUBLE: return "double";
        case AST_TY_BYTE: return "byte";
        case AST_TY_SHORT: return "short";
        case AST_TY_BOOL: return "boolean";
        case AST_TY_CHAR: return "char";
        case AST_TY_STRING: return "String";
        case AST_TY_INT_ARRAY: return "int[]";
        case AST_TY_BYTE_ARRAY: return "byte[]";
        case AST_TY_CHAR_ARRAY: return "char[]";
        case AST_TY_SHORT_ARRAY: return "short[]";
        case AST_TY_LONG_ARRAY: return "long[]";
        case AST_TY_FLOAT_ARRAY: return "float[]";
        case AST_TY_DOUBLE_ARRAY: return "double[]";
        case AST_TY_STRING_ARRAY: return "String[]";
        case AST_TY_INT_ARRAY2: return "int[][]";
        case AST_TY_BYTE_ARRAY2: return "byte[][]";
        case AST_TY_CHAR_ARRAY2: return "char[][]";
        case AST_TY_SHORT_ARRAY2: return "short[][]";
        case AST_TY_STRING_ARRAY2: return "String[][]";
        case AST_TY_LONG_ARRAY2: return "long[][]";
        case AST_TY_FLOAT_ARRAY2: return "float[][]";
        case AST_TY_DOUBLE_ARRAY2: return "double[][]";
        case AST_TY_INT_ARRAY3: return "int[][][]";
        case AST_TY_BYTE_ARRAY3: return "byte[][][]";
        case AST_TY_CHAR_ARRAY3: return "char[][][]";
        case AST_TY_SHORT_ARRAY3: return "short[][][]";
        case AST_TY_STRING_ARRAY3: return "String[][][]";
        case AST_TY_LONG_ARRAY3: return "long[][][]";
        case AST_TY_FLOAT_ARRAY3: return "float[][][]";
        case AST_TY_DOUBLE_ARRAY3: return "double[][][]";
        case AST_TY_REF_ARRAY: return t.cls ? t.cls : "Object[]"; /* 显示用组件名+[] 见下 */
        case AST_TY_REF_ARRAY2: return t.cls ? t.cls : "Object[][]";
        case AST_TY_REF_ARRAY3: return t.cls ? t.cls : "Object[][][]";
        case AST_TY_OBJECT: return t.cls ? t.cls : "Object";
        case AST_TY_VOID: default: return "void";
    }
}

/* 形如 m(int, String) 的签名文本，用于诊断 */
static void method_sig_text(const AstMethod *m, char *buf, size_t cap) {
    size_t n = 0;
    int w = snprintf(buf, cap, "%s(", m->name ? m->name : "?");
    if (w > 0) n = (size_t)w;
    for (int i = 0; i < m->param_count && n + 2 < cap; i++) {
        w = snprintf(buf + n, cap - n, "%s%s", i ? ", " : "",
                     ty_display(m->params[i].type));
        if (w < 0) break;
        n += (size_t)w;
    }
    if (n + 2 <= cap) snprintf(buf + n, cap - n, ")");
}

static int method_same_signature(const AstMethod *a, const AstMethod *b) {
    if (!a->name || !b->name || strcmp(a->name, b->name) != 0) return 0;
    if (a->param_count != b->param_count) return 0;
    for (int k = 0; k < a->param_count; k++) {
        if (!ty_same(a->params[k].type, b->params[k].type)) return 0;
    }
    return 1;
}

/* 覆写返回类型：相同，或引用类型协变（子返回可赋给父返回）；void 仅对 void。 */
static int return_override_ok(const Sema *S, AstTypeRef parent, AstTypeRef child) {
    if (parent.kind == AST_TY_VOID && child.kind == AST_TY_VOID) return 1;
    if (parent.kind == AST_TY_VOID || child.kind == AST_TY_VOID) return 0;
    if (ty_same(parent, child)) return 1;
    if (is_ref_type(parent) && is_ref_type(child)) {
        return ty_assignable(S, parent, child);
    }
    return 0;
}

static int check_one_override_return(Sema *S, const AstMethod *child,
                                     const AstMethod *parent) {
    if (return_override_ok(S, parent->return_type, child->return_type)) return 0;
    char msg[192];
    snprintf(msg, sizeof(msg), "return type %s is not compatible with %s",
             ty_display(child->return_type), ty_display(parent->return_type));
    fail_at(S, child->line, child->col, msg);
    return -1;
}

/* 沿 from 的接口图查同签名祖先方法的返回类型。 */
static int check_iface_override_returns(Sema *S, const AstMethod *m, int from,
                                        int depth) {
    if (from < 0 || depth > 32) return 0;
    const ClassInfo *info = &S->classes[from];
    for (int k = 0; k < info->iface_count; k++) {
        int ii = info->ifaces[k];
        const AstClass *iface = S->classes[ii].decl;
        for (int j = 0; j < iface->method_count; j++) {
            const AstMethod *om = &iface->methods[j];
            if (om->is_static) continue;
            if (!method_same_signature(m, om)) continue;
            if (check_one_override_return(S, m, om) != 0) return -1;
        }
        if (check_iface_override_returns(S, m, ii, depth + 1) != 0) return -1;
    }
    return 0;
}

/* 对类/接口自身每个实例方法，沿超类与父接口检查覆写返回类型兼容性。 */
static int check_override_returns(Sema *S, int ci) {
    const AstClass *cl = S->classes[ci].decl;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (m->is_static) continue;
        if (m->name && m->name[0] == '<') continue; /* <init> */
        int guard = 0;
        for (int c = S->classes[ci].super; c >= 0 && guard++ <= S->class_count;
             c = S->classes[c].super) {
            const AstClass *sup = S->classes[c].decl;
            for (int j = 0; j < sup->method_count; j++) {
                const AstMethod *om = &sup->methods[j];
                if (om->is_static) continue;
                if (!method_same_signature(m, om)) continue;
                if (check_one_override_return(S, m, om) != 0) return -1;
            }
            if (check_iface_override_returns(S, m, c, 0) != 0) return -1;
        }
        if (check_iface_override_returns(S, m, ci, 0) != 0) return -1;
    }
    return 0;
}

/* 在类继承链上找 req 的具体实现；抽象声明或 static 都不算实现
   （JLS 8.4.8.1：抽象的覆写会「挡住」父类的实现）。 */
static int has_concrete_impl(const Sema *S, int ci, const AstMethod *req) {
    int guard = 0;
    for (int c = ci; c >= 0 && guard++ <= S->class_count; c = S->classes[c].super) {
        const AstClass *cl = S->classes[c].decl;
        for (int i = 0; i < cl->method_count; i++) {
            const AstMethod *m = &cl->methods[i];
            if (!method_same_signature(m, req)) continue;
            if (m->is_static || m->is_abstract) return 0;
            return 1;
        }
    }
    return 0;
}

static int check_one_abstract(Sema *S, int ci, const AstClass *decl,
                              const AstMethod *req) {
    if (has_concrete_impl(S, ci, req)) return 0;
    char sig[160];
    method_sig_text(req, sig, sizeof(sig));
    char msg[352];
    snprintf(msg, sizeof(msg),
             "%s is not abstract and does not override abstract method %s in %s",
             S->classes[ci].decl->name, sig, decl->name);
    fail_at(S, req->line, req->col, msg);
    return -1;
}

/* 递归检查一个类型的所有（传递）父接口里的抽象方法 */
static int check_iface_impls(Sema *S, int ci, int from, int depth) {
    if (from < 0 || depth > 32) return 0;
    const ClassInfo *info = &S->classes[from];
    for (int k = 0; k < info->iface_count; k++) {
        int ii = info->ifaces[k];
        const AstClass *iface = S->classes[ii].decl;
        for (int i = 0; i < iface->method_count; i++) {
            if (!iface->methods[i].is_abstract) continue;
            if (check_one_abstract(S, ci, iface, &iface->methods[i]) != 0) return -1;
        }
        if (check_iface_impls(S, ci, ii, depth + 1) != 0) return -1;
    }
    return 0;
}

/* JLS 8.1.1.1：具体类必须实现所有抽象方法（含自己声明的）。
   接口与 abstract 类把这件事留给子类，这里直接放过。 */
static int check_abstract_impl(Sema *S, int ci) {
    const AstClass *cl = S->classes[ci].decl;
    if (cl->is_interface || cl->is_abstract) return 0;
    int guard = 0;
    for (int c = ci; c >= 0 && guard++ <= S->class_count; c = S->classes[c].super) {
        const AstClass *k = S->classes[c].decl;
        for (int i = 0; i < k->method_count; i++) {
            if (!k->methods[i].is_abstract) continue;
            if (check_one_abstract(S, ci, k, &k->methods[i]) != 0) return -1;
        }
        if (check_iface_impls(S, ci, c, 0) != 0) return -1;
    }
    return 0;
}

/* ---------- 默认方法冲突（JLS 9.4.1.3） ---------- */

/* 一个签名在某个接口里的声明 */
typedef struct {
    int iface;              /* 声明它的接口在类型表里的下标 */
    const AstMethod *m;
} DefaultDecl;

/* ifaces[0..n) 里有没有「与 m 同签名」的方法；有就写入 out[(*count)++] */
static void collect_sig_decls(const Sema *S, const int *ifaces, int ifn,
                              const AstMethod *m, DefaultDecl *out, int *count,
                              int cap) {
    for (int i = 0; i < ifn && *count < cap; i++) {
        const AstClass *iface = S->classes[ifaces[i]].decl;
        for (int k = 0; k < iface->method_count; k++) {
            const AstMethod *cand = &iface->methods[k];
            if (!method_same_signature(cand, m)) continue;
            if (cand->is_static) continue;      /* static 不参与继承 */
            out[*count].iface = ifaces[i];
            out[*count].m = cand;
            (*count)++;
            break;
        }
    }
}

/* JLS 9.4.1.3：一个类型从两个**无关**的父接口继承了同签名的默认方法时，
   必须在自身里覆写一个；否则 javac 报 types A and B are incompatible。
   相关的接口（子接口覆写了父接口的）不算冲突——子接口的声明胜出。 */
static int check_default_conflicts(Sema *S, int ci) {
    const AstClass *cl = S->classes[ci].decl;

    /* 收集 ci 的所有（传递）父接口 */
    int ifaces_buf[64];
    int *ifaces = ifaces_buf;
    int ifn = 0;
    if (S->class_count > 64) {
        ifaces = calloc((size_t)S->class_count, sizeof(*ifaces));
        if (!ifaces) return 0;
    }
    for (int j = 0; j < S->class_count; j++) {
        if (j == ci || !class_is_interface(S, j)) continue;
        if (!class_is_sub_rec(S, ci, j, 0)) continue;
        ifaces[ifn++] = j;
    }
    if (ifn < 2) {
        if (ifaces != ifaces_buf) free(ifaces);
        return 0;
    }

    int rc = 0;
    /* 同一个签名只判定一次：从「默认方法」入手遍历 */
    for (int i = 0; i < ifn && rc == 0; i++) {
        const AstClass *iface = S->classes[ifaces[i]].decl;
        for (int k = 0; k < iface->method_count && rc == 0; k++) {
            const AstMethod *m = &iface->methods[k];
            if (!m->name || m->is_ctor || m->is_static || m->is_abstract) continue;
            /* 已经处理过这个签名？看 i 之前的接口里有没有同样的默认方法 */
            int seen = 0;
            for (int p = 0; p < i && !seen; p++) {
                const AstClass *prev = S->classes[ifaces[p]].decl;
                for (int q = 0; q < prev->method_count; q++) {
                    if (method_same_signature(&prev->methods[q], m) &&
                        !prev->methods[q].is_abstract &&
                        !prev->methods[q].is_static) {
                        seen = 1;
                        break;
                    }
                }
            }
            if (seen) continue;

            /* 本类型（或它的父类链）自己声明了就覆盖了接口的默认方法 */
            int own = 0;
            int guard = 0;
            for (int c = ci; c >= 0 && guard++ <= S->class_count && !own;
                 c = S->classes[c].super) {
                const AstClass *k2 = S->classes[c].decl;
                for (int q = 0; q < k2->method_count; q++) {
                    if (method_same_signature(&k2->methods[q], m)) { own = 1; break; }
                }
            }
            if (own) continue;

            DefaultDecl decls[64];
            int dn = 0;
            collect_sig_decls(S, ifaces, ifn, m, decls, &dn, 64);
            if (dn < 2) continue;

            /* 只留极大元：被更具体的子接口覆写掉的声明不算 */
            int first = -1, second = -1;
            for (int a = 0; a < dn; a++) {
                if (decls[a].m->is_abstract) continue;
                int shadowed = 0;
                for (int b = 0; b < dn; b++) {
                    if (a == b) continue;
                    if (class_is_sub_rec(S, decls[b].iface, decls[a].iface, 0)) {
                        shadowed = 1;
                        break;
                    }
                }
                if (shadowed) continue;
                if (first < 0) first = a;
                else if (second < 0) second = a;
            }
            if (first < 0 || second < 0) continue;

            char sig[160];
            char msg[512];
            method_sig_text(m, sig, sizeof(sig));
            snprintf(msg, sizeof(msg),
                     "types %s and %s are incompatible; %s %s inherits unrelated "
                     "defaults for %s from types %s and %s",
                     S->classes[decls[first].iface].decl->name,
                     S->classes[decls[second].iface].decl->name,
                     cl->is_interface ? "interface" : "class", cl->name, sig,
                     S->classes[decls[first].iface].decl->name,
                     S->classes[decls[second].iface].decl->name);
            fail_at(S, cl->line, cl->col, msg);
            rc = -1;
        }
    }
    if (ifaces != ifaces_buf) free(ifaces);
    return rc;
}

/* 接口与抽象类不能实例化（JLS 15.9.1） */
static int check_instantiable(Sema *S, const char *cls, int line, int col) {    int ci = class_index(S, cls);
    if (ci < 0) return 0;
    if (S->classes[ci].decl->is_interface || S->classes[ci].decl->is_abstract) {
        char msg[224];
        snprintf(msg, sizeof(msg), "%s is abstract; cannot be instantiated", cls);
        fail_at(S, line, col, msg);
        return -1;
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
    /* 同名同参数的方法（含构造器重载）不能重复定义 */
    for (int i = 0; i < cl->method_count; i++) {
        for (int j = 0; j < i; j++) {
            const AstMethod *a = &cl->methods[i];
            const AstMethod *b = &cl->methods[j];
            if (strcmp(a->name, b->name) != 0) continue;
            if (a->param_count != b->param_count) continue;
            int same = 1;
            for (int k = 0; k < a->param_count; k++) {
                if (!ty_same(a->params[k].type, b->params[k].type)) {
                    same = 0;
                    break;
                }
            }
            if (!same) continue;
            char msg[192];
            snprintf(msg, sizeof(msg), "%s '%s' is already defined",
                     a->is_ctor ? "constructor" : "method",
                     a->is_ctor ? cl->name : a->name);
            fail_at(S, a->line, a->col, msg);
            return -1;
        }
    }
    return 0;
}

/* ---------- 构造器链 ---------- */

static int has_ctor(const AstClass *cl) {
    for (int i = 0; i < cl->method_count; i++) {
        if (cl->methods[i].is_ctor) return 1;
    }
    return 0;
}

/* JLS 8.8.9：类没有声明任何构造器时，隐式补一个无参构造器，
   访问级别与类相同，体内只有隐式 super()。 */
static int synthesize_default_ctor(Sema *S, AstClass *cl) {
    AstMethod *methods = realloc(cl->methods,
                                 (size_t)(cl->method_count + 1) * sizeof(*methods));
    if (!methods) {
        fail_at(S, cl->line, cl->col, "out of memory");
        return -1;
    }
    cl->methods = methods;
    AstMethod *m = &cl->methods[cl->method_count];
    memset(m, 0, sizeof(*m));
    m->name = dup_text("<init>");
    if (!m->name) {
        fail_at(S, cl->line, cl->col, "out of memory");
        return -1;
    }
    m->line = cl->line;
    m->col = cl->col;
    m->return_type = ast_ty_builtin(AST_TY_VOID);
    m->is_ctor = 1;
    m->access = cl->is_public ? AST_ACCESS_PUBLIC : AST_ACCESS_PACKAGE;
    cl->method_count++;
    return 0;
}

static int block_insert_front(Sema *S, AstBlock *b, const AstStmt *s,
                              int line, int col) {
    AstStmt *items = realloc(b->items, (size_t)(b->count + 1) * sizeof(*items));
    if (!items) {
        fail_at(S, line, col, "out of memory");
        return -1;
    }
    b->items = items;
    if (b->count > 0) {
        memmove(&b->items[1], &b->items[0], (size_t)b->count * sizeof(*items));
    }
    b->items[0] = *s;
    b->count++;
    return 0;
}

/* ---------- 局部类对 effectively-final 局部变量的捕获 ---------- */

typedef struct {
    char *name;
    AstTypeRef type;
} CaptureCand;

static int cap_has_name(char **names, int count, const char *name) {
    if (!name) return 1;
    for (int i = 0; i < count; i++)
        if (names[i] && strcmp(names[i], name) == 0) return 1;
    return 0;
}

static void cap_add_name(char ***names, int *count, const char *name) {
    if (!name || cap_has_name(*names, *count, name)) return;
    char **tmp = realloc(*names, (size_t)(*count + 1) * sizeof(char *));
    if (!tmp) return;
    *names = tmp;
    (*names)[(*count)++] = dup_text(name);
}

static void cap_add_cand(CaptureCand **c, int *n, const char *name,
                         AstTypeRef type) {
    if (!name) return;
    /* 追加而不是去重：内层同名声明遮蔽外层，恢复作用域时按 count 回退。 */
    CaptureCand *tmp = realloc(*c, (size_t)(*n + 1) * sizeof(*tmp));
    if (!tmp) return;
    *c = tmp;
    (*c)[*n].name = dup_text(name);
    (*c)[*n].type = type;
    (*n)++;
}

static void cap_truncate(CaptureCand *c, int *n, int save) {
    for (int i = save; i < *n; i++) free(c[i].name);
    *n = save;
}

/* 按词法顺序收集局部类声明点之前、仍在作用域内的局部变量与形参。
   返回 1 表示找到了目标局部类声明（此时保留沿途候选）。 */
static int collect_scope_block(const AstBlock *b, const char *simple_name,
                               int target_line, CaptureCand **c, int *n);
static int collect_scope_stmt(const AstStmt *s, const char *simple_name,
                              int target_line, CaptureCand **c, int *n);

/* 子块有独立作用域：未命中目标时回退其局部声明。 */
static int collect_scope_child(const AstBlock *b, const char *simple_name,
                               int target_line, CaptureCand **c, int *n) {
    int save = *n;
    if (collect_scope_block(b, simple_name, target_line, c, n))
        return 1;
    cap_truncate(*c, n, save);
    return 0;
}

static int collect_scope_block(const AstBlock *b, const char *simple_name,
                               int target_line, CaptureCand **c, int *n) {
    if (!b) return 0;
    for (int i = 0; i < b->count; i++) {
        if (collect_scope_stmt(&b->items[i], simple_name, target_line, c, n))
            return 1;
    }
    return 0;
}

static int collect_scope_catch(const AstCatch *ct, const char *simple_name,
                               int target_line, CaptureCand **c, int *n) {
    if (!ct) return 0;
    int save = *n;
    if (ct->var_name && ct->type_count > 0)
        cap_add_cand(c, n, ct->var_name, ct->type_names ? ast_ty_object(ct->type_names[0]) : ast_ty_builtin(AST_TY_OBJECT));
    if (collect_scope_block(&ct->body, simple_name, target_line, c, n))
        return 1;
    cap_truncate(*c, n, save);
    return 0;
}

static int collect_scope_stmt(const AstStmt *s, const char *simple_name,
                              int target_line, CaptureCand **c, int *n) {
    if (!s) return 0;
    if (s->kind == AST_ST_LOCAL_CLASS && s->local_class_name &&
        simple_name && strcmp(s->local_class_name, simple_name) == 0 &&
        (s->line == target_line ||
         (s->line <= target_line && target_line - s->line <= 2)))
        return 1;
    if ((s->kind == AST_ST_DECL || s->kind == AST_ST_FOREACH) && s->name)
        cap_add_cand(c, n, s->name, s->type);
    switch (s->kind) {
        case AST_ST_IF:
            if (collect_scope_child(&s->then_block, simple_name, target_line, c, n))
                return 1;
            if (collect_scope_child(&s->else_block, simple_name, target_line, c, n))
                return 1;
            break;
        case AST_ST_WHILE:
        case AST_ST_DO:
            if (collect_scope_child(&s->then_block, simple_name, target_line, c, n))
                return 1;
            break;
        case AST_ST_FOR: {
            int save = *n;
            if (s->for_init &&
                collect_scope_stmt(s->for_init, simple_name, target_line, c, n))
                return 1;
            if (collect_scope_block(&s->for_body, simple_name, target_line, c, n))
                return 1;
            cap_truncate(*c, n, save);
            break;
        }
        case AST_ST_BLOCK:
            if (collect_scope_child(&s->then_block, simple_name, target_line, c, n))
                return 1;
            break;
        case AST_ST_SWITCH: {
            int save = *n;
            for (int i = 0; i < s->case_count; i++) {
                if (collect_scope_block(&s->cases[i].body, simple_name,
                                        target_line, c, n))
                    return 1;
            }
            cap_truncate(*c, n, save);
            break;
        }
        case AST_ST_TRY: {
            int save = *n;
            for (int i = 0; i < s->resource_count; i++) {
                if (s->resources[i].var_name)
                    cap_add_cand(c, n, s->resources[i].var_name,
                                 s->resources[i].type);
            }
            if (collect_scope_block(&s->try_block, simple_name, target_line, c, n))
                return 1;
            cap_truncate(*c, n, save);
            for (int i = 0; i < s->catch_count; i++) {
                if (collect_scope_catch(&s->catches[i], simple_name,
                                        target_line, c, n))
                    return 1;
            }
            if (collect_scope_child(&s->finally_block, simple_name, target_line, c, n))
                return 1;
            break;
        }
        case AST_ST_LABEL:
            if (s->labeled_stmt &&
                collect_scope_stmt(s->labeled_stmt, simple_name, target_line, c, n))
                return 1;
            break;
        default:
            break;
    }
    return 0;
}

static void collect_inner_decls_stmt(AstStmt *s, char ***names, int *n) {
    if (!s) return;
    if (s->kind == AST_ST_DECL || s->kind == AST_ST_FOREACH)
        cap_add_name(names, n, s->name);
    for (int i = 0; i < s->then_block.count; i++)
        collect_inner_decls_stmt(&s->then_block.items[i], names, n);
    for (int i = 0; i < s->else_block.count; i++)
        collect_inner_decls_stmt(&s->else_block.items[i], names, n);
    for (int i = 0; i < s->for_body.count; i++)
        collect_inner_decls_stmt(&s->for_body.items[i], names, n);
    if (s->for_init) collect_inner_decls_stmt(s->for_init, names, n);
    if (s->for_update) collect_inner_decls_stmt(s->for_update, names, n);
    for (int i = 0; i < s->case_count; i++)
        for (int j = 0; j < s->cases[i].body.count; j++)
            collect_inner_decls_stmt(&s->cases[i].body.items[j], names, n);
    for (int i = 0; i < s->try_block.count; i++)
        collect_inner_decls_stmt(&s->try_block.items[i], names, n);
    for (int i = 0; i < s->catch_count; i++)
        for (int j = 0; j < s->catches[i].body.count; j++)
            collect_inner_decls_stmt(&s->catches[i].body.items[j], names, n);
    for (int i = 0; i < s->finally_block.count; i++)
        collect_inner_decls_stmt(&s->finally_block.items[i], names, n);
    if (s->labeled_stmt) collect_inner_decls_stmt(s->labeled_stmt, names, n);
}

static void collect_inner_decls_class(AstClass *cl, char ***names, int *n) {
    for (int i = 0; i < cl->field_count; i++)
        cap_add_name(names, n, cl->fields[i].name);
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        for (int k = 0; k < m->param_count; k++)
            cap_add_name(names, n, m->params[k].name);
        for (int k = 0; k < m->body.count; k++)
            collect_inner_decls_stmt(&m->body.items[k], names, n);
    }
}

static void scan_cap_expr(const AstExpr *e, CaptureCand *c, int cn,
                          char ***used, int *un, int depth);
static void scan_cap_block(const AstBlock *b, CaptureCand *c, int cn,
                           char ***used, int *un, int depth);
static void scan_cap_stmt(const AstStmt *s, CaptureCand *c, int cn,
                          char ***used, int *un, int depth);

static void scan_cap_expr(const AstExpr *e, CaptureCand *c, int cn,
                          char ***used, int *un, int depth) {
    if (!e || depth > 64) return;
    switch (e->kind) {
        case AST_EX_NAME:
            if (e->u.name.name && !cap_has_name(*used, *un, e->u.name.name)) {
                for (int i = 0; i < cn; i++) {
                    if (strcmp(c[i].name, e->u.name.name) == 0) {
                        cap_add_name(used, un, e->u.name.name);
                        break;
                    }
                }
            }
            break;
        case AST_EX_BIN: scan_cap_expr(e->u.bin.lhs, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.bin.rhs, c, cn, used, un, depth+1); break;
        case AST_EX_CMP: scan_cap_expr(e->u.cmp.lhs, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.cmp.rhs, c, cn, used, un, depth+1); break;
        case AST_EX_LOGIC: scan_cap_expr(e->u.logic.lhs, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.logic.rhs, c, cn, used, un, depth+1); break;
        case AST_EX_COND: scan_cap_expr(e->u.cond.cond, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.cond.then_expr, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.cond.else_expr, c, cn, used, un, depth+1); break;
        case AST_EX_INCDEC: scan_cap_expr(e->u.incdec.operand, c, cn, used, un, depth+1); break;
        case AST_EX_NEG: case AST_EX_BITNOT: case AST_EX_NOT: case AST_EX_ARRAY_LENGTH:
            scan_cap_expr(e->u.operand, c, cn, used, un, depth+1); break;
        case AST_EX_CALL:
            scan_cap_expr(e->u.call.receiver, c, cn, used, un, depth+1);
            for (int i = 0; i < e->u.call.arg_count; i++)
                scan_cap_expr(e->u.call.args[i], c, cn, used, un, depth+1);
            break;
        case AST_EX_FIELD:
            scan_cap_expr(e->u.field.object, c, cn, used, un, depth+1); break;
        case AST_EX_NEW_OBJECT:
            scan_cap_expr(e->u.new_object.qualifier, c, cn, used, un, depth+1);
            for (int i = 0; i < e->u.new_object.arg_count; i++)
                scan_cap_expr(e->u.new_object.args[i], c, cn, used, un, depth+1);
            break;
        case AST_EX_NEW_ARRAY:
            scan_cap_expr(e->u.new_array.size, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.new_array.size2, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.new_array.size3, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.new_array.init, c, cn, used, un, depth+1); break;
        case AST_EX_ARRAY_LOAD:
            scan_cap_expr(e->u.at.array, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.at.index, c, cn, used, un, depth+1); break;
        case AST_EX_CAST: case AST_EX_INSTANCEOF:
            scan_cap_expr(e->u.typeop.operand, c, cn, used, un, depth+1); break;
        case AST_EX_ASSIGN:
            scan_cap_expr(e->u.assign.lhs, c, cn, used, un, depth+1);
            scan_cap_expr(e->u.assign.rhs, c, cn, used, un, depth+1); break;
        case AST_EX_ARRAY_INIT:
            for (int i = 0; i < e->u.array_init.count; i++)
                scan_cap_expr(e->u.array_init.items[i], c, cn, used, un, depth+1);
            break;
        case AST_EX_SWITCH:
            if (e->u.switch_expr.stmt) {
                const AstStmt *sw = e->u.switch_expr.stmt;
                scan_cap_expr(sw->expr, c, cn, used, un, depth+1);
                for (int i = 0; i < sw->case_count; i++)
                    scan_cap_block(&sw->cases[i].body, c, cn, used, un, depth+1);
            }
            break;
        case AST_EX_LAMBDA:
            for (int i = 0; i < e->u.lambda.body_count; i++)
                scan_cap_stmt(&e->u.lambda.body_items[i], c, cn, used, un, depth+1);
            break;
        case AST_EX_METHOD_REF:
            scan_cap_expr(e->u.method_ref.receiver, c, cn, used, un, depth+1); break;
        default: break;
    }
}

static void scan_cap_stmt(const AstStmt *s, CaptureCand *c, int cn,
                          char ***used, int *un, int depth) {
    if (!s || depth > 64) return;
    scan_cap_expr(s->expr, c, cn, used, un, depth+1);
    scan_cap_expr(s->index, c, cn, used, un, depth+1);
    scan_cap_expr(s->index2, c, cn, used, un, depth+1);
    scan_cap_expr(s->index3, c, cn, used, un, depth+1);
    scan_cap_expr(s->object, c, cn, used, un, depth+1);
    for (int i = 0; i < s->arg_count; i++)
        scan_cap_expr(s->args[i], c, cn, used, un, depth+1);
    scan_cap_expr(s->for_cond, c, cn, used, un, depth+1);
    if (s->for_init) scan_cap_stmt(s->for_init, c, cn, used, un, depth+1);
    if (s->for_update) scan_cap_stmt(s->for_update, c, cn, used, un, depth+1);
    if (s->labeled_stmt) scan_cap_stmt(s->labeled_stmt, c, cn, used, un, depth+1);
    scan_cap_block(&s->then_block, c, cn, used, un, depth+1);
    scan_cap_block(&s->else_block, c, cn, used, un, depth+1);
    scan_cap_block(&s->for_body, c, cn, used, un, depth+1);
    for (int i = 0; i < s->case_count; i++)
        scan_cap_block(&s->cases[i].body, c, cn, used, un, depth+1);
    for (int i = 0; i < s->resource_count; i++)
        scan_cap_expr(s->resources[i].init, c, cn, used, un, depth+1);
    scan_cap_block(&s->try_block, c, cn, used, un, depth+1);
    for (int i = 0; i < s->catch_count; i++)
        scan_cap_block(&s->catches[i].body, c, cn, used, un, depth+1);
    scan_cap_block(&s->finally_block, c, cn, used, un, depth+1);
}

static void scan_cap_block(const AstBlock *b, CaptureCand *c, int cn,
                           char ***used, int *un, int depth) {
    if (!b) return;
    for (int i = 0; i < b->count; i++)
        scan_cap_stmt(&b->items[i], c, cn, used, un, depth+1);
}

/* 为局部类收集外层方法/参数候选、识别其自由变量并合成捕获字段，
   同时给每个构造器前置捕获参数并在 super/this 调用后写回字段。 */
static int setup_capture_class(Sema *S, AstClass *cl) {
    if (!cl || !cl->is_local || !cl->outer_name) return 0;
    const AstClass *outer = NULL;
    for (int i = 0; i < S->class_count; i++) {
        if (S->classes[i].decl && S->classes[i].decl->name &&
            strcmp(S->classes[i].decl->name, cl->outer_name) == 0) {
            outer = S->classes[i].decl;
            break;
        }
    }
    if (!outer) return 0;

    /* 只收集局部类声明所在的那个外层方法的形参及声明点前仍在作用域的局部变量。 */
    const char *simple = cl->name ? strrchr(cl->name, '$') : NULL;
    char simple_buf[256];
    simple = simple ? simple + 1 : cl->name;
    if (simple && simple[0]) {
        int all_digit = 1;
        for (const char *q = simple; *q; q++)
            if (*q < '0' || *q > '9') { all_digit = 0; break; }
        if (all_digit) {
            snprintf(simple_buf, sizeof(simple_buf), "%s", cl->name ? cl->name : "");
            char *sep = strrchr(simple_buf, '$');
            if (sep) {
                *sep = '\0';
                char *prev = strrchr(simple_buf, '$');
                simple = prev ? prev + 1 : simple_buf;
            }
        }
    }
    CaptureCand *cands = NULL;
    int cn = 0;
    int found_scope = 0;
    for (int mi = 0; mi < outer->method_count && !found_scope; mi++) {
        AstMethod *m = &outer->methods[mi];
        int save = cn;
        for (int k = 0; k < m->param_count; k++)
            cap_add_cand(&cands, &cn, m->params[k].name, m->params[k].type);
        if (simple && collect_scope_block(&m->body, simple, cl->line,
                                          &cands, &cn)) {
            found_scope = 1;
            break;
        }
        cap_truncate(cands, &cn, save);
    }
    if (!found_scope) {
        /* 退化路径：无法定位声明点时退回只扫描方法形参，避免误跨方法捕获。 */
        for (int mi = 0; mi < outer->method_count; mi++) {
            AstMethod *m = &outer->methods[mi];
            for (int k = 0; k < m->param_count; k++)
                cap_add_cand(&cands, &cn, m->params[k].name, m->params[k].type);
        }
    }
    if (cn == 0) { free(cands); return 0; }

    char **inner_decl = NULL;
    int inner_n = 0;
    collect_inner_decls_class(cl, &inner_decl, &inner_n);
    char **used = NULL;
    int un = 0;
    for (int i = 0; i < cl->field_count; i++)
        scan_cap_expr(cl->fields[i].init, cands, cn, &used, &un, 0);
    for (int i = 0; i < cl->method_count; i++)
        scan_cap_block(&cl->methods[i].body, cands, cn, &used, &un, 0);

    for (int i = 0; i < un; i++) {
        const char *nm = used[i];
        if (cap_has_name(inner_decl, inner_n, nm)) continue;
        AstTypeRef ty = ast_ty_builtin(AST_TY_OBJECT);
        for (int k = cn - 1; k >= 0; k--) {
            if (strcmp(cands[k].name, nm) == 0) { ty = cands[k].type; break; }
        }
        /* 合成捕获字段 */
        AstField *nf = realloc(cl->fields, (size_t)(cl->field_count + 1) * sizeof(*nf));
        if (!nf) { fail_at(S, cl->line, cl->col, "out of memory"); return -1; }
        cl->fields = nf;
        AstField *f = &cl->fields[cl->field_count++];
        memset(f, 0, sizeof(*f));
        f->name = dup_text(nm);
        f->type = ty;
        f->access = AST_ACCESS_PRIVATE;
        f->line = cl->line;
        f->col = cl->col;
        char **cnm = realloc(cl->capture_names,
                             (size_t)(cl->capture_count + 1) * sizeof(char *));
        if (!cnm) { fail_at(S, cl->line, cl->col, "out of memory"); return -1; }
        cl->capture_names = cnm;
        cl->capture_names[cl->capture_count++] = dup_text(nm);
    }

    /* 构造器前置捕获参数，并写回捕获字段 */
    for (int ci = 0; ci < cl->capture_count; ci++) {
        const char *nm = cl->capture_names[ci];
        char pname[160];
        snprintf(pname, sizeof(pname), "$cap$%s", nm);
        for (int i = 0; i < cl->method_count; i++) {
            AstMethod *m = &cl->methods[i];
            if (!m->is_ctor) continue;
            AstParam *np = realloc(m->params,
                                   (size_t)(m->param_count + 1) * sizeof(*np));
            if (!np) { fail_at(S, m->line, m->col, "out of memory"); return -1; }
            m->params = np;
            if (m->param_count > 0)
                memmove(&m->params[1], &m->params[0],
                        (size_t)m->param_count * sizeof(*np));
            memset(&m->params[0], 0, sizeof(*np));
            m->params[0].name = dup_text(pname);
            AstTypeRef fty = ast_ty_builtin(AST_TY_OBJECT);
            for (int fi = 0; fi < cl->field_count; fi++)
                if (cl->fields[fi].name && strcmp(cl->fields[fi].name, nm) == 0)
                    fty = cl->fields[fi].type;
            m->params[0].type = fty;
            m->param_count++;
            AstStmt st;
            memset(&st, 0, sizeof(st));
            st.kind = AST_ST_FIELD_STORE;
            st.line = m->line;
            st.col = m->col;
            st.name = dup_text(nm);
            st.object = ast_alloc_expr();
            st.expr = ast_alloc_expr();
            if (!st.name || !st.object || !st.expr) {
                fail_at(S, m->line, m->col, "out of memory");
                return -1;
            }
            st.object->kind = AST_EX_NAME;
            st.object->line = m->line;
            st.object->col = m->col;
            st.object->u.name.name = dup_text("this");
            st.expr->kind = AST_EX_NAME;
            st.expr->line = m->line;
            st.expr->col = m->col;
            st.expr->u.name.name = dup_text(pname);
            int at = (m->body.count > 0 &&
                      m->body.items[0].kind == AST_ST_CTOR_CALL) ? 1 : 0;
            AstStmt *items = realloc(m->body.items,
                                     (size_t)(m->body.count + 1) * sizeof(*items));
            if (!items) { fail_at(S, m->line, m->col, "out of memory"); return -1; }
            m->body.items = items;
            if (m->body.count > at)
                memmove(&m->body.items[at + 1], &m->body.items[at],
                        (size_t)(m->body.count - at) * sizeof(*items));
            m->body.items[at] = st;
            m->body.count++;
        }
    }
    for (int i = 0; i < cn; i++) free(cands[i].name);
    free(cands);
    for (int i = 0; i < inner_n; i++) free(inner_decl[i]);
    free(inner_decl);
    for (int i = 0; i < un; i++) free(used[i]);
    free(used);
    return 0;
}

/* 非 static 成员内部类：合成 this$0 字段，并给每个构造器前置外层实例参数，
   在构造器调用 super/this 之后写入 this$0。调用点参数由 AST_EX_NEW_OBJECT
   解析时自动前置。 */
static int setup_inner_class(Sema *S, AstClass *cl) {
    if (!cl || !cl->outer_name || cl->is_local || cl->is_anonymous ||
        cl->is_static_nested)
        return 0;
    int has = 0;
    for (int i = 0; i < cl->field_count; i++) {
        if (cl->fields[i].name && strcmp(cl->fields[i].name, "this$0") == 0)
            has = 1;
    }
    if (!has) {
        AstField *nf = realloc(cl->fields,
                               (size_t)(cl->field_count + 1) * sizeof(*nf));
        if (!nf) {
            fail_at(S, cl->line, cl->col, "out of memory");
            return -1;
        }
        cl->fields = nf;
        AstField *f = &cl->fields[cl->field_count++];
        memset(f, 0, sizeof(*f));
        f->name = dup_text("this$0");
        f->type = ast_ty_object(cl->outer_name);
        f->access = AST_ACCESS_PRIVATE;
        f->line = cl->line;
        f->col = cl->col;
        if (!f->name) {
            fail_at(S, cl->line, cl->col, "out of memory");
            return -1;
        }
    }
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (!m->is_ctor) continue;
        AstParam *np = realloc(m->params,
                               (size_t)(m->param_count + 1) * sizeof(*np));
        if (!np) {
            fail_at(S, m->line, m->col, "out of memory");
            return -1;
        }
        m->params = np;
        if (m->param_count > 0) {
            memmove(&m->params[1], &m->params[0],
                    (size_t)m->param_count * sizeof(*np));
        }
        memset(&m->params[0], 0, sizeof(*np));
        m->params[0].name = dup_text("this$0");
        m->params[0].type = ast_ty_object(cl->outer_name);
        m->param_count++;
        if (!m->params[0].name) {
            fail_at(S, m->line, m->col, "out of memory");
            return -1;
        }
        /* 插入 this.this$0 = this$0; 位于显式/隐式 super 调用之后 */
        AstStmt st;
        memset(&st, 0, sizeof(st));
        st.kind = AST_ST_FIELD_STORE;
        st.line = m->line;
        st.col = m->col;
        st.name = dup_text("this$0");
        st.expr = ast_alloc_expr();
        st.object = ast_alloc_expr();
        if (!st.name || !st.expr || !st.object) {
            fail_at(S, m->line, m->col, "out of memory");
            return -1;
        }
        st.object->kind = AST_EX_NAME;
        st.object->line = m->line;
        st.object->col = m->col;
        st.object->u.name.name = dup_text("this");
        st.expr->kind = AST_EX_NAME;
        st.expr->line = m->line;
        st.expr->col = m->col;
        st.expr->u.name.name = dup_text("this$0");
        int at = (m->body.count > 0 &&
                  m->body.items[0].kind == AST_ST_CTOR_CALL) ? 1 : 0;
        AstStmt *items = realloc(m->body.items,
                                 (size_t)(m->body.count + 1) * sizeof(*items));
        if (!items) {
            fail_at(S, m->line, m->col, "out of memory");
            return -1;
        }
        m->body.items = items;
        if (m->body.count > at) {
            memmove(&m->body.items[at + 1], &m->body.items[at],
                    (size_t)(m->body.count - at) * sizeof(*items));
        }
        m->body.items[at] = st;
        m->body.count++;
    }
    return 0;
}

/* 把每个构造器规范化：首句必须是显式构造器调用，否则补一个隐式 super()
   （JLS 8.8.7）。这一步在 resolve 之前完成，之后构造器链就是普通语句。 */
static int normalize_ctors(Sema *S, AstClass *cl) {
    /* 接口没有构造器（JLS 9.1.5），不要补 <init> */
    if (cl->is_interface) return 0;
    if (!has_ctor(cl) && synthesize_default_ctor(S, cl) != 0) return -1;
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (!m->is_ctor) continue;
        for (int k = 1; k < m->body.count; k++) {
            if (m->body.items[k].kind == AST_ST_CTOR_CALL) {
                fail_at(S, m->body.items[k].line, m->body.items[k].col,
                        "constructor invocation must be the first statement");
                return -1;
            }
        }
        if (m->body.count > 0 && m->body.items[0].kind == AST_ST_CTOR_CALL) continue;
        AstStmt s;
        memset(&s, 0, sizeof(s));
        s.kind = AST_ST_CTOR_CALL;
        s.is_super = 1;
        s.line = m->line;
        s.col = m->col;
        if (block_insert_front(S, &m->body, &s, m->line, m->col) != 0) return -1;
    }
    return 0;
}

/* JLS 7.6：一个编译单元最多一个 public 顶层类。javac 的完整规则还要求文件名与
   之相同；本工程的用例文件名是 snake_case，因此只检查数量。 */
static int check_unit_visibility(Sema *S, const AstProgram *p) {
    for (int i = 0; i < p->class_count; i++) {
        const AstClass *cl = &p->classes[i];
        if (!cl->is_public) continue;
        /* 模块批编译把多个源文件合并到同一张类型表，按声明的源文件分组检查 */
        for (int k = 0; k < i; k++) {
            const AstClass *seen = &p->classes[k];
            if (!seen->is_public) continue;
            if (seen->src_name != cl->src_name && seen->src_name && cl->src_name &&
                strcmp(seen->src_name, cl->src_name) != 0)
                continue;
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "only one public class per compilation unit: '%s' and '%s'",
                     seen->name, cl->name);
            fail_at(S, cl->line, cl->col, msg);
            return -1;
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

/* 解析一个字段描述符（可能是返回类型，也可能是参数表中的一项），
   把 *pp 推进到该描述符之后。引用类型名会 intern 进 S 的临时池。 */
static AstTypeRef ty_from_desc_at(Sema *S, const char **pp) {
    const char *p = pp ? *pp : NULL;
    if (!p || !*p) return ast_ty_builtin(AST_TY_VOID);
    if (*p == '[') {
        const char *start = p;
        while (*p == '[') p++;
        if (*p == 'L') {
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
        } else if (*p) {
            p++;
        }
        char buf[256];
        size_t n = (size_t)(p - start);
        if (n >= sizeof(buf)) n = sizeof(buf) - 1;
        memcpy(buf, start, n);
        buf[n] = 0;
        *pp = p;
        AstTypeRef a = ast_ty_from_array_binary(S, buf);
        if (a.kind != AST_TY_VOID) return a;
        return ast_ty_object("java/lang/Object");
    }
    AstTypeRef t = ast_ty_builtin(AST_TY_VOID);
    switch (*p) {
        case 'V': t = ast_ty_builtin(AST_TY_VOID); *pp = p + 1; return t;
        case 'I': t = ast_ty_builtin(AST_TY_INT); *pp = p + 1; return t;
        case 'J': t = ast_ty_builtin(AST_TY_LONG); *pp = p + 1; return t;
        case 'F': t = ast_ty_builtin(AST_TY_FLOAT); *pp = p + 1; return t;
        case 'D': t = ast_ty_builtin(AST_TY_DOUBLE); *pp = p + 1; return t;
        case 'B': t = ast_ty_builtin(AST_TY_BYTE); *pp = p + 1; return t;
        case 'S': t = ast_ty_builtin(AST_TY_SHORT); *pp = p + 1; return t;
        case 'Z': t = ast_ty_builtin(AST_TY_BOOL); *pp = p + 1; return t;
        case 'C': t = ast_ty_builtin(AST_TY_CHAR); *pp = p + 1; return t;
        case 'L': {
            const char *semi = strchr(p, ';');
            if (!semi || semi <= p + 1) {
                *pp = p + 1;
                return ast_ty_object("java/lang/Object");
            }
            size_t n = (size_t)(semi - p - 1);
            char name[256];
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, p + 1, n);
            name[n] = 0;
            *pp = semi + 1;
            const char *interned = sema_intern(S, name);
            if (!interned) return ast_ty_builtin(AST_TY_VOID);
            if (strcmp(interned, "java/lang/String") == 0)
                return ast_ty_builtin(AST_TY_STRING);
            return ast_ty_object(interned);
        }
        default:
            *pp = p + 1;
            return t;
    }
}

/* 解析字段描述符（如 I、Ljava/lang/String;、[I）。 */
static AstTypeRef ty_from_field_desc(Sema *S, const char *desc) {
    const char *p = desc;
    return ty_from_desc_at(S, &p);
}

/* ---------- 外部类（classpath / Bootstrap）的成员查找 ---------- */

static AstAccess ast_access_from_flags(uint16_t flags) {
    if (flags & ACC_PUBLIC) return AST_ACCESS_PUBLIC;
    if (flags & ACC_PROTECTED) return AST_ACCESS_PROTECTED;
    if (flags & ACC_PRIVATE) return AST_ACCESS_PRIVATE;
    return AST_ACCESS_PACKAGE;
}

/* 常量池下标指向 CONSTANT_Class 时取其二进制名（用于 super_class / interfaces）。 */
static const char *cf_cp_class_name_at(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

/* 把方法描述符 + 访问标志转换成接近 AstMethod 的临时结构，供参数适用性与
   实参检查复用（params 数组由调用方 free）。 */
static int external_desc_to_ast_method(Sema *S, const char *desc, uint16_t flags,
                                       AstMethod *out) {
    if (!S || !desc || desc[0] != '(' || !out) return -1;
    memset(out, 0, sizeof(*out));
    int cap = 0, count = 0;
    AstParam *params = NULL;
    const char *p = desc + 1;
    while (*p && *p != ')') {
        if (!params || count >= cap) {
            int ncap = cap ? cap * 2 : 4;
            AstParam *np = realloc(params, (size_t)ncap * sizeof(*np));
            if (!np) {
                free(params);
                return -1;
            }
            params = np;
            cap = ncap;
        }
        params[count].name = NULL;
        params[count].type = ty_from_desc_at(S, &p);
        count++;
    }
    if (*p != ')') {
        free(params);
        return -1;
    }
    p++;
    out->return_type = ty_from_desc_at(S, &p);
    out->params = params;
    out->param_count = count;
    out->is_static = (flags & ACC_STATIC) ? 1 : 0;
    out->is_varargs = (flags & ACC_VARARGS) ? 1 : 0;
    out->is_abstract = (flags & ACC_ABSTRACT) ? 1 : 0;
    out->is_native = (flags & ACC_NATIVE) ? 1 : 0;
    out->access = ast_access_from_flags(flags);
    return 0;
}

typedef struct {
    char *desc;              /* malloc：命中方法的描述符 */
    char *signature;         /* malloc：泛型 Signature，可能为 NULL */
    char *decl_owner;        /* malloc：真正声明该方法的类二进制名 */
    uint16_t flags;          /* 原始方法访问标志 */
    int access;              /* AstAccess */
    int is_static;
    int is_varargs;
    int is_interface_owner;  /* 命中方法的声明类是接口 */
    int receiver_is_interface; /* 调用接收者的静态类型本身是接口 */
    uint16_t owner_flags;    /* 声明类自身的 ACC_INTERFACE / ACC_ABSTRACT 等 */
    char **throws_names;     /* 外部方法的 Exceptions 属性（二进制名） */
    int throws_count;
} ExternalMethodHit;

/* 沿外部类的 super 链与父接口图做一次按名查找（JVMS 5.4.3.3 / 5.4.3.4），
   mode 与本地 method_lookup 相同：LOOK_EXACT → LOOK_VARARGS → LOOK_ARITY → LOOK_ANY。
   每层类文件按需读取，命中后复制所需字符串立即释放解码结果。 */
static int external_lookup_walk(Sema *S, const char *cls_name, const char *method_name,
                                AstExpr **args, int argc, int mode,
                                ExternalMethodHit *out, int depth,
                                int inherit, int static_only) {
    if (depth > 32 || !cls_name || !cls_name[0]) return 0;
    size_t len = 0;
    uint8_t *bytes = NULL;
    if (cp_read_class(S->classpath, cls_name, &bytes, &len) != 0) return 0;
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    if (cf_read(bytes, len, &cf) != 0) {
        free(bytes);
        return 0;
    }
    int found = 0;
    if (depth == 0) {
        out->receiver_is_interface = (cf.access_flags & ACC_INTERFACE) ? 1 : 0;
    }
    for (uint16_t i = 0; i < cf.methods_count; i++) {
        const MethodInfo *mi = &cf.methods[i];
        const char *nm = cf_utf8(&cf, mi->name_index);
        if (!nm || strcmp(nm, method_name) != 0) continue;
        if (mi->access_flags & ACC_BRIDGE) continue; /* 跳过泛型桥方法 */
        if (static_only && !(mi->access_flags & ACC_STATIC)) continue;
        const char *d = cf_utf8(&cf, mi->desc_index);
        if (!d) continue;
        int match = 0;
        if (mode == LOOK_ANY) {
            match = 1;
        } else if (mode == LOOK_ARITY) {
            match = (desc_arg_count(d) == argc);
        } else {
            AstMethod tmp;
            if (external_desc_to_ast_method(S, d, mi->access_flags, &tmp) == 0) {
                if (mode == LOOK_EXACT) {
                    match = params_applicable(S, &tmp, args, argc);
                } else {
                    match = params_applicable_varargs_pack(S, &tmp, args, argc);
                }
                free(tmp.params);
            }
        }
        if (!match) continue;
        const char *sig = mi->signature_index
                              ? cf_utf8(&cf, mi->signature_index)
                              : NULL;
        out->desc = dup_text(d);
        out->signature = sig ? dup_text(sig) : NULL;
        out->decl_owner = dup_text(cls_name);
        out->throws_names = NULL;
        out->throws_count = 0;
        if (mi->throws_count > 0) {
            out->throws_names = calloc((size_t)mi->throws_count, sizeof(char *));
            if (!out->throws_names) {
                free(out->desc);
                free(out->signature);
                free(out->decl_owner);
                out->desc = NULL;
                out->signature = NULL;
                out->decl_owner = NULL;
                cf_free(&cf);
                free(bytes);
                return -1;
            }
            for (uint16_t ti = 0; ti < mi->throws_count; ti++) {
                const char *en = cf_cp_class_name_at(&cf, mi->throws_types[ti]);
                out->throws_names[ti] = en ? dup_text(en) : NULL;
            }
            out->throws_count = mi->throws_count;
        }
        if (!out->desc || (mi->signature_index && sig && !out->signature) ||
            !out->decl_owner) {
            free(out->desc);
            free(out->signature);
            free(out->decl_owner);
            for (int ti = 0; ti < out->throws_count; ti++) {
                free(out->throws_names[ti]);
            }
            free(out->throws_names);
            out->desc = NULL;
            out->signature = NULL;
            out->decl_owner = NULL;
            out->throws_names = NULL;
            out->throws_count = 0;
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        out->flags = mi->access_flags;
        out->access = ast_access_from_flags(mi->access_flags);
        out->is_static = (mi->access_flags & ACC_STATIC) ? 1 : 0;
        out->is_varargs = (mi->access_flags & ACC_VARARGS) ? 1 : 0;
        out->is_interface_owner = (cf.access_flags & ACC_INTERFACE) ? 1 : 0;
        out->owner_flags = cf.access_flags;
        found = 1;
        break;
    }
    if (found) {
        cf_free(&cf);
        free(bytes);
        return 1;
    }
    char super_name[256];
    super_name[0] = 0;
    const char *sn = cf_cp_class_name_at(&cf, cf.super_class);
    if (sn && strlen(sn) < sizeof(super_name)) strcpy(super_name, sn);
    int icount = cf.interfaces_count;
    char (*inames)[256] = NULL;
    if (icount > 0) {
        inames = calloc((size_t)icount, sizeof(*inames));
        if (!inames) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        for (int k = 0; k < icount; k++) {
            const char *in = cf_cp_class_name_at(&cf, cf.interfaces[k]);
            if (in && strlen(in) < sizeof(inames[k])) strcpy(inames[k], in);
            else inames[k][0] = 0;
        }
    }
    cf_free(&cf);
    free(bytes);

    int r = 0;
    if (inherit && super_name[0] && strcmp(super_name, cls_name) != 0) {
        r = external_lookup_walk(S, super_name, method_name, args, argc, mode,
                                 out, depth + 1, inherit, static_only);
    }
    for (int k = 0; inherit && k < icount && r == 0; k++) {
        if (inames[k][0] && strcmp(inames[k], cls_name) != 0) {
            r = external_lookup_walk(S, inames[k], method_name, args, argc, mode,
                                     out, depth + 1, inherit, static_only);
        }
    }
    free(inames);
    return r;
}

static int resolve_external_instance_method(Sema *S, const char *owner,
                                            const char *name, AstExpr **args,
                                            int argc, ExternalMethodHit *out) {
    memset(out, 0, sizeof(*out));
    if (!owner || !name) return -1;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        int r = external_lookup_walk(S, owner, name, args, argc, mode, out, 0, 1, 0);
        if (r < 0) return -1;
        if (r > 0) return 0;
    }
    return -1;
}

static int resolve_external_static_method(Sema *S, const char *owner,
                                          const char *name, AstExpr **args,
                                          int argc, ExternalMethodHit *out) {
    memset(out, 0, sizeof(*out));
    if (!owner || !name) return -1;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        int r = external_lookup_walk(S, owner, name, args, argc, mode, out, 0, 1, 1);
        if (r < 0) return -1;
        if (r > 0) return 0;
    }
    return -1;
}

/* 构造器不继承：只查当前类自己的 <init>。选择顺序与普通方法一致；
   松散 varargs 命中后由 check_external_ctor_call 记录打包位置。 */
static int resolve_external_ctor(Sema *S, const char *owner, AstExpr **args,
                                 int argc, ExternalMethodHit *out) {
    memset(out, 0, sizeof(*out));
    if (!owner) return -1;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        int r = external_lookup_walk(S, owner, "<init>", args, argc, mode,
                                     out, 0, 0, 0);
        if (r < 0) return -1;
        if (r > 0) return 0;
    }
    return -1;
}

typedef struct {
    char *desc;
    char *signature;
    char *decl_owner;
    uint16_t flags;
    int access;
    int is_static;
    int is_final;
} ExternalFieldHit;

static int external_field_walk(Sema *S, const char *cls_name, const char *field_name,
                               ExternalFieldHit *out, int depth) {
    if (depth > 32 || !cls_name || !cls_name[0] || !field_name) return 0;
    size_t len = 0;
    uint8_t *bytes = NULL;
    if (cp_read_class(S->classpath, cls_name, &bytes, &len) != 0) return 0;
    if (!bytes) return 0;
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    if (cf_read(bytes, len, &cf) != 0) {
        free(bytes);
        return 0;
    }
    int found = 0;
    for (uint16_t i = 0; i < cf.fields_count; i++) {
        const FieldInfo *fi = &cf.fields[i];
        const char *nm = cf_utf8(&cf, fi->name_index);
        if (!nm || strcmp(nm, field_name) != 0) continue;
        const char *d = cf_utf8(&cf, fi->desc_index);
        if (!d) continue;
        const char *sig = fi->signature_index
                              ? cf_utf8(&cf, fi->signature_index)
                              : NULL;
        out->desc = dup_text(d);
        out->signature = sig ? dup_text(sig) : NULL;
        out->decl_owner = dup_text(cls_name);
        if (!out->desc || (fi->signature_index && sig && !out->signature) ||
            !out->decl_owner) {
            free(out->desc);
            free(out->signature);
            free(out->decl_owner);
            out->desc = NULL;
            out->signature = NULL;
            out->decl_owner = NULL;
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        out->flags = fi->access_flags;
        out->access = ast_access_from_flags(fi->access_flags);
        out->is_static = (fi->access_flags & ACC_STATIC) ? 1 : 0;
        out->is_final = (fi->access_flags & ACC_FINAL) ? 1 : 0;
        found = 1;
        break;
    }
    if (found) {
        cf_free(&cf);
        free(bytes);
        return 1;
    }

    char super_name[256];
    super_name[0] = 0;
    const char *sn = cf_cp_class_name_at(&cf, cf.super_class);
    if (sn && strlen(sn) < sizeof(super_name)) strcpy(super_name, sn);
    int icount = cf.interfaces_count;
    char (*inames)[256] = NULL;
    if (icount > 0) {
        inames = calloc((size_t)icount, sizeof(*inames));
        if (!inames) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        for (int k = 0; k < icount; k++) {
            const char *in = cf_cp_class_name_at(&cf, cf.interfaces[k]);
            if (in && strlen(in) < sizeof(inames[k])) strcpy(inames[k], in);
            else inames[k][0] = 0;
        }
    }
    cf_free(&cf);
    free(bytes);

    int r = 0;
    if (super_name[0] && strcmp(super_name, cls_name) != 0) {
        r = external_field_walk(S, super_name, field_name, out, depth + 1);
    }
    for (int k = 0; k < icount && r == 0; k++) {
        if (inames[k][0] && strcmp(inames[k], cls_name) != 0) {
            r = external_field_walk(S, inames[k], field_name, out, depth + 1);
        }
    }
    free(inames);
    return r;
}

static int resolve_external_field(Sema *S, const char *owner, const char *name,
                                  ExternalFieldHit *out) {
    memset(out, 0, sizeof(*out));
    if (!owner || !name) return -1;
    int r = external_field_walk(S, owner, name, out, 0);
    return r > 0 ? 0 : -1;
}

static void external_method_hit_free(ExternalMethodHit *hit) {
    if (!hit) return;
    free(hit->desc);
    free(hit->signature);
    free(hit->decl_owner);
    for (int i = 0; i < hit->throws_count; i++) free(hit->throws_names[i]);
    free(hit->throws_names);
    hit->desc = NULL;
    hit->signature = NULL;
    hit->decl_owner = NULL;
    hit->throws_names = NULL;
    hit->throws_count = 0;
}

static void external_field_hit_free(ExternalFieldHit *hit) {
    if (!hit) return;
    free(hit->desc);
    free(hit->signature);
    free(hit->decl_owner);
    hit->desc = NULL;
    hit->signature = NULL;
    hit->decl_owner = NULL;
}

/* ---------- 外部泛型 Signature 的最小实参替换 ---------- */

static int ext_read_class(Sema *S, const char *name, ClassFile *cf,
                          uint8_t **bytes);

typedef struct {
    char name[64];
    AstTypeRef type;
    int resolved; /* 0=仅声明未推断，1=已绑定，2=多个实参类型冲突 */
    char wildcard; /* 0=具体实参；'+' extends；'-' super；'*' 无界通配符 */
} ExtTypeVar;

typedef struct {
    ExtTypeVar items[32];
    int count;
} ExtTypeMap;

static const ExtTypeVar *ext_map_find(const ExtTypeMap *map, const char *name) {
    if (!map || !name) return NULL;
    for (int i = 0; i < map->count; i++) {
        if (strcmp(map->items[i].name, name) == 0) return &map->items[i];
    }
    return NULL;
}

static void ext_map_put(Sema *S, ExtTypeMap *map, const char *name,
                        AstTypeRef type, int resolved) {
    if (!map || !name || map->count >= 32) return;
    ExtTypeVar *var = &map->items[map->count++];
    memset(var, 0, sizeof(*var));
    snprintf(var->name, sizeof(var->name), "%s", name);
    var->type = type;
    var->resolved = resolved;
    if (var->type.cls) var->type.cls = sema_intern(S, var->type.cls);
}

/* 跳过一个 JVMS 4.7.9.1 字段/方法类型签名，返回类型结尾后的位置。 */
static const char *generic_sig_skip_type(const char *p) {
    if (!p) return p;
    while (*p == '[') p++;
    if (*p == 'L') {
        int angle = 0;
        while (*p) {
            if (*p == '<') angle++;
            else if (*p == '>') angle--;
            else if (*p == ';' && angle == 0) {
                p++;
                break;
            }
            p++;
        }
    } else if (*p == 'T') {
        while (*p && *p != ';') p++;
        if (*p == ';') p++;
    } else if (*p) {
        p++;
    }
    return p;
}

/* 跳过类/方法的类型形参段 <T:...;U:...;>。 */
static const char *generic_sig_skip_formals(const char *p) {
    if (!p || *p != '<') return p;
    int angle = 0;
    do {
        if (*p == '<') angle++;
        else if (*p == '>') angle--;
        p++;
    } while (*p && angle > 0);
    return p;
}

/* 若类型签名直接是类型变量（如 TT;），复制变量名并返回 1。
   数组、参数化类型等复合签名不在直接变量替换切片内。 */
static int generic_sig_var_name(const char *p, char *name, size_t cap) {
    if (!p || !name || cap == 0 || *p != 'T') return 0;
    p++;
    size_t n = 0;
    while (*p && *p != ';' && n + 1 < cap) name[n++] = *p++;
    name[n] = 0;
    return n > 0 && *p == ';';
}

/* 收集 <T:Ljava/lang/Object;U:...;> 中的类型变量名。 */
static int generic_sig_collect_formals(const char *p, ExtTypeMap *map) {
    if (!p || *p != '<' || !map) return 0;
    p++;
    while (*p && *p != '>' && map->count < 32) {
        const char *start = p;
        while (*p && *p != ':' && *p != '>') p++;
        size_t n = (size_t)(p - start);
        if (n >= sizeof(map->items[0].name)) n = sizeof(map->items[0].name) - 1;
        ExtTypeVar *var = &map->items[map->count++];
        memset(var, 0, sizeof(*var));
        memcpy(var->name, start, n);
        var->name[n] = 0;

        if (*p == ':') {
            p++;
            if (*p && *p != ':' && *p != '>') p = generic_sig_skip_type(p);
        }
        while (*p == ':') {
            p++;
            if (*p && *p != ':' && *p != '>') p = generic_sig_skip_type(p);
        }
    }
    return map->count;
}

/* 解析 Lraw<args>; 形式的类类型签名；剥离嵌套实参，只保留擦除 raw 名和
   最外层实参区间。 */
static int generic_sig_class_parts(const char *p, char *raw, size_t raw_cap,
                                  const char **args, const char **args_end,
                                  const char **next) {
    if (!p || *p != 'L' || !raw || raw_cap == 0) return 0;
    p++;
    size_t n = 0;
    int depth = 0;
    while (*p) {
        if (*p == '<') {
            if (depth == 0) {
                if (args) *args = p + 1;
            }
            depth++;
        } else if (*p == '>') {
            depth--;
            if (depth == 0 && args_end) *args_end = p;
        } else if (*p == ';' && depth == 0) {
            break;
        } else if (depth == 0 && n + 1 < raw_cap) {
            raw[n++] = *p;
        }
        p++;
    }
    if (*p != ';') return 0;
    raw[n] = 0;
    if (args && !*args) *args = NULL;
    if (args_end && !*args_end) *args_end = NULL;
    if (next) *next = p + 1;
    return raw[0] != 0;
}

/* 跳过一个类型实参；JVM Signature 的多个实参之间没有逗号。 */
static const char *generic_arg_skip(const char *p) {
    if (!p) return p;
    if (*p == '*') return p + 1;
    if (*p == '+' || *p == '-') p++;
    return generic_sig_skip_type(p);
}

/* 取参数化类型最外层最后一个类型实参中的裸变量名。
   用于识别 AGenericFunction<T,R> 的 R 返回位置；通配符仅剥掉一层方差标记。 */
static int generic_sig_last_type_var(const char *sig, char *var, size_t cap) {
    char raw[256];
    const char *args = NULL, *args_end = NULL;
    if (!generic_sig_class_parts(sig, raw, sizeof(raw), &args, &args_end, NULL) ||
        !args || !args_end || args == args_end)
        return 0;

    const char *p = args;
    const char *last = args;
    while (p && p < args_end) {
        last = p;
        p = generic_arg_skip(p);
    }
    if (!p || p != args_end) return 0;
    if (*last == '+' || *last == '-') last++;
    return generic_sig_var_name(last, var, cap);
}

/* 取一个类型签名的擦除 raw 名；未替换类型变量按其上界 Object 处理。 */
static int generic_erased_raw(const char *p, char *raw, size_t cap) {
    if (!p || !raw || cap == 0) return 0;
    while (*p == '[') p++;
    if (*p == 'L') {
        return generic_sig_class_parts(p, raw, cap, NULL, NULL, NULL);
    }
    if (*p == 'T') {
        snprintf(raw, cap, "java/lang/Object");
        return 1;
    }
    if (*p) {
        raw[0] = *p;
        raw[1] = 0;
        return 1;
    }
    return 0;
}

static int generic_sig_ref_subtype(const Sema *S, const char *sub,
                                   const char *super) {
    if (!sub || !super) return 0;

    while (*sub == '[' && *super == '[') {
        sub++;
        super++;
    }
    if (*sub != *super) return 0;

    if (*sub == 'L') {
        char sub_raw[256], super_raw[256];
        const char *sub_args = NULL, *sub_end = NULL;
        const char *super_args = NULL, *super_end = NULL;
        if (!generic_sig_class_parts(sub, sub_raw, sizeof(sub_raw),
                                     &sub_args, &sub_end, NULL) ||
            !generic_sig_class_parts(super, super_raw, sizeof(super_raw),
                                     &super_args, &super_end, NULL))
            return 0;

        int parameterized = generic_view_assignable(S, super, NULL, sub);
        if (parameterized >= 0) return parameterized;
        return class_name_is_sub(S, sub_raw, super_raw);
    }

    if (*sub == 'T' || *super == 'T')
        return class_name_is_sub(S, "java/lang/Object", "java/lang/Object");
    return *sub == *super;
}

static int generic_type_exact(const char *a, const char *a_end,
                              const char *b, const char *b_end) {
    const char *a_next = generic_sig_skip_type(a);
    const char *b_next = generic_sig_skip_type(b);
    size_t an = (size_t)(a_next - a);
    size_t bn = (size_t)(b_next - b);
    if (a_next != a_end || b_next != b_end || an != bn) return 0;
    return strncmp(a, b, an) == 0;
}

/* JLS 4.5.1 类型实参包含关系的教学切片：
   - 具体不变位置要求完全相同的类型；
   - ? extends B 接受 B 子类型/上界更窄的 extends 通配符；
   - ? super B 接受 B 超类型/下界更宽的 super 通配符；
   - 不建模通配符捕获后的完整类型变量推断。 */
static int generic_arg_contains(const Sema *S,
                                const char *dst, const char *dst_end,
                                const char *src, const char *src_end) {
    if (!dst || !src || dst >= dst_end || src >= src_end) return 0;

    if (*dst == '*') return 1;

    char dst_wild = 0;
    const char *dst_bound = dst;
    if (*dst == '+' || *dst == '-') {
        dst_wild = *dst;
        dst_bound++;
    }

    char src_wild = 0;
    const char *src_bound = src;
    if (*src == '*') {
        src_wild = '*';
    } else if (*src == '+' || *src == '-') {
        src_wild = *src;
        src_bound++;
    }

    if (!dst_wild) {
        if (src_wild) return 0;
        return generic_type_exact(dst, dst_end, src, src_end);
    }

    if (dst_wild == '+') {
        if (src_wild == '*') {
            char bound[256];
            return generic_erased_raw(dst_bound, bound, sizeof(bound)) &&
                   strcmp(bound, "java/lang/Object") == 0;
        }
        if (src_wild == '+')
            return generic_sig_ref_subtype(S, src_bound, dst_bound);
        if (src_wild == '-')
            return 0; /* 仅当 dst 上界为 Object 且做捕获转换时可进一步放宽 */
        return generic_sig_ref_subtype(S, src_bound, dst_bound);
    }

    /* dst 为 ? super B */
    if (src_wild == '-')
        return generic_sig_ref_subtype(S, dst_bound, src_bound);
    if (src_wild)
        return 0;
    return generic_sig_ref_subtype(S, dst_bound, src_bound);
}

static int generic_parameterized_assignable(const Sema *S,
                                            const char *dst_sig,
                                            const char *src_sig) {
    if (!dst_sig || !src_sig || *dst_sig != 'L' || *src_sig != 'L')
        return -1;

    char dst_raw[256], src_raw[256];
    const char *dp = NULL, *dend = NULL, *sp = NULL, *send = NULL;
    if (!generic_sig_class_parts(dst_sig, dst_raw, sizeof(dst_raw),
                                 &dp, &dend, NULL) ||
        !generic_sig_class_parts(src_sig, src_raw, sizeof(src_raw),
                                 &sp, &send, NULL))
        return -1;

    /* raw 父类到参数化子类的实参映射仍由继承 DFS 负责；这里只判定同一泛型
       raw 类型的外层实参，避免把 Box<String> 错当成 Box<Object>。 */
    if (!dp || !dend || !sp || !send || strcmp(dst_raw, src_raw) != 0)
        return -1;

    while (dp < dend && sp < send) {
        const char *dseg = generic_arg_skip(dp);
        const char *sseg = generic_arg_skip(sp);
        if (!dseg || dseg <= dp || dseg > dend ||
            !sseg || sseg <= sp || sseg > send ||
            !generic_arg_contains(S, dp, dseg, sp, sseg))
            return 0;

        dp = dseg;
        sp = sseg;
        if (dp < dend && *dp == ',') dp++;
        if (sp < send && *sp == ',') sp++;
    }
    return dp == dend && sp == send;
}

/* 检查方法形参签名中是否存在“接收者通配符捕获变量”的不变嵌套使用。
   直接 T 只限制 extends/无界捕获（? super T 仍可按下界写入）；进入
   Pair<T>、Consumer<T> 等不变类型实参后，? super 捕获也不能接受一个
   已按 String 构造的嵌套对象。方法签名自身写出的 ? extends/? super 使用
   点通配符交给 generic_arg_contains，不在此做捕获身份拒绝。 */
static char generic_param_capture_info(const char *p,
                                       const ExtTypeMap *class_map,
                                       const ExtTypeMap *method_map,
                                       int nested, int *arg_index) {
    if (arg_index) *arg_index = -1;
    if (!p) return 0;

    while (*p == '[') {
        p++;
        nested = 1;
    }

    if (*p == 'T') {
        char name[64];
        if (!generic_sig_var_name(p, name, sizeof(name))) return 0;
        if (method_map && ext_map_find(method_map, name)) return 0;

        const ExtTypeVar *var = class_map ? ext_map_find(class_map, name) : NULL;
        if (!var) return 0;
        if (var->wildcard == '+' || var->wildcard == '*')
            return var->wildcard == '*' ? '*' : '+';
        if (nested && var->wildcard == '-') return '-';
        return 0;
    }

    if (*p == 'L') {
        char raw[256];
        const char *args = NULL, *args_end = NULL;
        if (!generic_sig_class_parts(p, raw, sizeof(raw),
                                     &args, &args_end, NULL) ||
            !args || !args_end)
            return 0;

        const char *q = args;
        int index = 0;
        while (q < args_end) {
            if (*q == ',') {
                q++;
                continue;
            }

            char child_cap = 0;
            if (*q == '*') {
                q++;
            } else if (*q == '+' || *q == '-') {
                /* 使用点通配符的边界由实参包含检查处理，避免把
                   Consumer<? super T> 与 Consumer<T> 混为一谈。 */
                char use_wildcard = *q;
                q++;
                const char *after = generic_sig_skip_type(q);
                if (!after || after <= q) break;
                q = after;
                (void)use_wildcard;
            } else {
                child_cap = generic_param_capture_info(
                    q, class_map, method_map, 1, NULL);
                q = generic_sig_skip_type(q);
            }

            if (child_cap) {
                /* 多态目标只展开最外层函数式接口；记录该接口的直接实参位置。 */
                if (arg_index) *arg_index = index;
                return child_cap;
            }
            index++;
            if (q < args_end && *q == ',') q++;
        }
    }

    return 0;
}

/* 把替换后的 Signature 片段写入固定缓冲区。只保留类型结构，不建立完整
   参数化 AST；嵌套实参中的类类型变量会被递归替换。 */
static int generic_sig_emit(const char *p,
                            const ExtTypeMap *class_map,
                            const ExtTypeMap *method_map,
                            char *buf, size_t cap, size_t *len,
                            const char **next) {
    if (!p || !buf || cap == 0 || !len) return 0;

    if (*p == 'T') {
        char name[64];
        if (!generic_sig_var_name(p, name, sizeof(name))) return 0;
        const ExtTypeVar *var = method_map ? ext_map_find(method_map, name) : NULL;
        if (!var) var = class_map ? ext_map_find(class_map, name) : NULL;

        const char *replacement = "Ljava/lang/Object;";
        char class_buf[320];
        if (var && var->resolved == 1) {
            if (var->type.sig) {
                replacement = var->type.sig;
            } else if (var->type.kind == AST_TY_STRING) {
                replacement = "Ljava/lang/String;";
            } else if (var->type.kind == AST_TY_OBJECT && var->type.cls) {
                snprintf(class_buf, sizeof(class_buf), "L%s;", var->type.cls);
                replacement = class_buf;
            }
        }
        size_t n = strlen(replacement);
        if (*len + n + 1 > cap) return 0;
        memcpy(buf + *len, replacement, n);
        *len += n;
        buf[*len] = 0;
        if (next) *next = generic_sig_skip_type(p);
        return 1;
    }

    if (*p == 'L') {
        char raw[256];
        const char *args = NULL, *args_end = NULL, *np = NULL;
        if (!generic_sig_class_parts(p, raw, sizeof(raw), &args, &args_end, &np))
            return 0;

        size_t piece = strlen(raw) + 2;
        if (*len + piece + 1 > cap) return 0;
        buf[(*len)++] = 'L';
        memcpy(buf + *len, raw, strlen(raw));
        *len += strlen(raw);

        if (args && args_end && args < args_end) {
            if (*len + 2 > cap) return 0;
            buf[(*len)++] = '<';
            buf[*len] = 0;

            const char *q = args;
            while (q < args_end) {
                while (q < args_end && (*q == '+' || *q == '-' || *q == ' ')) {
                    if (*len + 2 > cap) return 0;
                    buf[(*len)++] = *q++;
                    buf[*len] = 0;
                }
                const char *after = NULL;
                if (!generic_sig_emit(q, class_map, method_map,
                                      buf, cap, len, &after) || !after)
                    return 0;
                q = after;
                if (q < args_end && *q == ',') {
                    if (*len + 2 > cap) return 0;
                    buf[(*len)++] = ',';
                    buf[*len] = 0;
                    q++;
                }
            }

            if (*len + 3 > cap) return 0;
            buf[(*len)++] = '>';
            buf[(*len)++] = ';';
            buf[*len] = 0;
        } else {
            if (*len + 2 > cap) return 0;
            buf[(*len)++] = ';';
            buf[*len] = 0;
        }
        if (next) *next = np;
        return 1;
    }

    if (*p == '[') {
        if (*len + 2 > cap) return 0;
        buf[(*len)++] = '[';
        buf[*len] = 0;
        return generic_sig_emit(p + 1, class_map, method_map,
                               buf, cap, len, next);
    }

    if (*p) {
        if (*len + 2 > cap) return 0;
        buf[(*len)++] = *p;
        buf[*len] = 0;
        if (next) *next = p + 1;
        return 1;
    }
    return 0;
}

/* 解析一个 Signature 类型。方法自有类型变量优先于类类型变量；未推断/冲突的
   方法变量按其擦除上界 Object 处理。参数化类型的语义类型取 raw 类，同时在
   AstTypeRef.sig 保留替换后的完整 Signature，供下一级调用继续传递实参。 */
static int generic_sig_parse_type(Sema *S, const char *p,
                                  const ExtTypeMap *class_map,
                                  const ExtTypeMap *method_map,
                                  AstTypeRef *out, const char **next) {
    if (!p || !out) return 0;

    const char *cursor = p;
    if (*p == 'T') {
        char name[64];
        if (!generic_sig_var_name(p, name, sizeof(name))) return 0;
        const ExtTypeVar *var = method_map ? ext_map_find(method_map, name) : NULL;
        if (!var) var = class_map ? ext_map_find(class_map, name) : NULL;
        if (var && var->resolved == 1) {
            *out = var->type;
        } else {
            *out = ast_ty_object(sema_intern(S, "java/lang/Object"));
        }
        cursor = generic_sig_skip_type(p);
    } else if (*p == 'L') {
        char raw[256];
        const char *np = NULL;
        if (!generic_sig_class_parts(p, raw, sizeof(raw), NULL, NULL, &np))
            return 0;
        const char *interned = sema_intern(S, raw);
        if (!interned) return 0;
        *out = strcmp(interned, "java/lang/String") == 0
                   ? ast_ty_builtin(AST_TY_STRING)
                   : ast_ty_object(interned);
        cursor = np;
    } else if (*p == '[') {
        return 0; /* 顶层数组元素中的 T 替换留待后续切片；嵌套实参内可递归透传 */
    } else {
        AstTypeRef primitive = ty_from_desc_at(S, &cursor);
        if (cursor == p) return 0;
        *out = primitive;
    }

    char substituted[1024];
    size_t sig_len = 0;
    const char *sig_next = NULL;
    if (generic_sig_emit(p, class_map, method_map,
                         substituted, sizeof(substituted), &sig_len,
                         &sig_next) &&
        sig_len > 0 && (!next || sig_next == cursor)) {
        out->sig = sema_intern(S, substituted);
    }
    if (next) *next = cursor;
    return 1;
}

static int ext_generic_formal_names(Sema *S, const char *owner,
                                    ExtTypeMap *formals) {
    ClassFile cf;
    uint8_t *bytes = NULL;
    memset(&cf, 0, sizeof(cf));
    if (ext_read_class(S, owner, &cf, &bytes) != 0) return 0;
    const char *sig = cf.signature_index ? cf_utf8(&cf, cf.signature_index) : NULL;
    int n = sig ? generic_sig_collect_formals(sig, formals) : 0;
    cf_free(&cf);
    free(bytes);
    return n;
}

static void ext_generic_bind_actuals(Sema *S, const char *args,
                                     const char *args_end,
                                     const ExtTypeMap *child_map,
                                     const char *parent_owner,
                                     ExtTypeMap *parent_map) {
    if (!args || !args_end || args >= args_end) return;
    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    ext_generic_formal_names(S, parent_owner, &formals);

    const char *p = args;
    int i = 0;
    while (p < args_end && i < formals.count) {
        while (p < args_end && *p == ' ') p++;
        if (p >= args_end) break;

        char wildcard = 0;
        if (*p == '+' || *p == '-') {
            wildcard = *p++;
        } else if (*p == '*') {
            wildcard = '*';
            p++;
        }

        AstTypeRef actual;
        const char *np = NULL;
        if (wildcard == '*') {
            actual = ast_ty_object(sema_intern(S, "java/lang/Object"));
            np = p;
        } else {
            if (!generic_sig_parse_type(S, p, child_map, NULL, &actual, &np))
                break;
            p = np;
        }
        ext_map_put(S, parent_map, formals.items[i].name, actual, 1);
        parent_map->items[parent_map->count - 1].wildcard = wildcard;
        i++;
        if (p < args_end && *p == ',') p++;
    }
}

static int ext_generic_map_walk(Sema *S, const char *current,
                                const char *wanted_decl,
                                const ExtTypeMap *current_map, int depth,
                                ExtTypeMap *out) {
    if (!current || !wanted_decl || depth > 32) return 0;
    if (strcmp(current, wanted_decl) == 0) {
        *out = *current_map;
        return 1;
    }

    ClassFile cf;
    uint8_t *bytes = NULL;
    memset(&cf, 0, sizeof(cf));
    if (ext_read_class(S, current, &cf, &bytes) != 0) return 0;

    ExtTypeMap child_map = *current_map;
    const char *sig = cf.signature_index ? cf_utf8(&cf, cf.signature_index) : NULL;
    const char *p = sig ? generic_sig_skip_formals(sig) : NULL;

    char super_raw[256] = {0};
    const char *super_args = NULL;
    const char *super_args_end = NULL;
    const char *after_super = p;
    if (p && *p == 'L') {
        if (generic_sig_class_parts(p, super_raw, sizeof(super_raw),
                                    &super_args, &super_args_end, &after_super)) {
            p = after_super;
        } else {
            super_raw[0] = 0;
            p = NULL;
        }
    }
    if (!super_raw[0]) {
        const char *sn = cf_cp_class_name_at(&cf, cf.super_class);
        if (sn) snprintf(super_raw, sizeof(super_raw), "%s", sn);
    }

    char (*ifaces)[256] = NULL;
    ExtTypeMap *iface_maps = NULL;
    int icount = (int)cf.interfaces_count;
    if (icount > 0) {
        ifaces = calloc((size_t)icount, sizeof(*ifaces));
        iface_maps = calloc((size_t)icount, sizeof(*iface_maps));
        if (ifaces && iface_maps) {
            const char *ip = p;
            for (int i = 0; i < icount; i++) {
                const char *in = cf_cp_class_name_at(&cf, cf.interfaces[i]);
                if (in) snprintf(ifaces[i], sizeof(ifaces[i]), "%s", in);

                memset(&iface_maps[i], 0, sizeof(iface_maps[i]));
                if (ip && *ip == 'L') {
                    char raw[256];
                    const char *args = NULL, *args_end = NULL, *np = NULL;
                    if (generic_sig_class_parts(ip, raw, sizeof(raw), &args,
                                                &args_end, &np) &&
                        strcmp(raw, ifaces[i]) == 0) {
                        ext_generic_bind_actuals(S, args, args_end, &child_map,
                                                 ifaces[i], &iface_maps[i]);
                        ip = np;
                    } else {
                        ip = NULL;
                    }
                }
            }
        }
    }

    ExtTypeMap super_map;
    memset(&super_map, 0, sizeof(super_map));
    if (super_raw[0]) {
        ext_generic_bind_actuals(S, super_args, super_args_end, &child_map,
                                 super_raw, &super_map);
    }

    /* Signature 中的指针指向 ClassFile 常量池，递归读取下一个类前先释放。 */
    cf_free(&cf);
    free(bytes);

    int found = 0;
    if (super_raw[0] &&
        ext_generic_map_walk(S, super_raw, wanted_decl, &super_map,
                             depth + 1, out)) {
        found = 1;
    }

    for (int i = 0; !found && ifaces && iface_maps && i < icount; i++) {
        if (!ifaces[i][0]) continue;
        if (ext_generic_map_walk(S, ifaces[i], wanted_decl, &iface_maps[i],
                                 depth + 1, out)) {
            found = 1;
        }
    }

    free(ifaces);
    free(iface_maps);
    return found;
}

static int ext_generic_decl_map_with_sig(Sema *S, const char *view_owner,
                                         const char *view_sig,
                                         const char *decl_owner,
                                         ExtTypeMap *out) {
    memset(out, 0, sizeof(*out));

    /* 接收者自身可能是参数化类型（例如方法返回的 Pair<String,Integer>），
       此时 view_owner 是擦除 raw 类，实参保存在 AstTypeRef.sig。 */
    if (view_owner && view_sig && *view_sig == 'L') {
        char raw[256];
        const char *args = NULL, *args_end = NULL;
        if (generic_sig_class_parts(view_sig, raw, sizeof(raw), &args,
                                    &args_end, NULL) &&
            strcmp(raw, view_owner) == 0) {
            ext_generic_bind_actuals(S, args, args_end, NULL,
                                     view_owner, out);
        }
    }

    if (!view_owner || !decl_owner || strcmp(view_owner, decl_owner) == 0)
        return 1;

    ExtTypeMap initial = *out;
    return ext_generic_map_walk(S, view_owner, decl_owner, &initial, 0, out);
}

/* 把任意子类视图（常见为没有 Signature 实参的 raw 外部子类）映射到目标泛型
   父类型，并逐实参执行包含检查。无法建立完整映射时返回 -1，交给旧的 raw
   继承/未检查转换逻辑，避免把教学切片误报成硬错误。 */
static int generic_view_assignable(const Sema *S, const char *dst_sig,
                                   const char *src_owner,
                                   const char *src_sig) {
    /* 继承映射会把解析出的类名/签名驻留到 sema 临时池；调用链的类型谓词
       本身保持 const，实际 S 在 typecheck 阶段始终可变。 */
    Sema *MS = (Sema *)(void *)S;
    if (!dst_sig || *dst_sig != 'L') return -1;

    char dst_raw[256];
    const char *dargs = NULL, *dargs_end = NULL;
    if (!generic_sig_class_parts(dst_sig, dst_raw, sizeof(dst_raw),
                                 &dargs, &dargs_end, NULL) ||
        !dargs || !dargs_end || dargs == dargs_end)
        return -1;

    if (src_sig && *src_sig == 'L') {
        int same_view = generic_parameterized_assignable(S, dst_sig, src_sig);
        if (same_view >= 0) return same_view;
    }

    const char *owner = src_owner;
    const char *sig = src_sig;
    char sig_raw[256];
    if (sig && *sig == 'L') {
        if (!generic_sig_class_parts(sig, sig_raw, sizeof(sig_raw),
                                     NULL, NULL, NULL))
            return -1;
        owner = sig_raw;
    }
    if (!owner) return -1;

    ExtTypeMap formals;
    ExtTypeMap mapped;
    memset(&formals, 0, sizeof(formals));
    memset(&mapped, 0, sizeof(mapped));
    if (!ext_generic_formal_names(MS, dst_raw, &formals) ||
        formals.count == 0)
        return -1;
    if (!ext_generic_decl_map_with_sig(MS, owner, sig, dst_raw, &mapped))
        return -1;

    const char *dp = dargs;
    for (int i = 0; i < formals.count; i++) {
        const char *dnext = generic_arg_skip(dp);
        if (!dnext || dnext <= dp || dnext > dargs_end) return -1;

        const ExtTypeVar *var = ext_map_find(&mapped, formals.items[i].name);
        if (!var || var->resolved != 1 || !var->type.sig) return -1;

        char source_arg[1100];
        size_t len = 0;
        if (var->wildcard == '*') {
            snprintf(source_arg, sizeof(source_arg), "*");
        } else {
            if (var->wildcard == '+' || var->wildcard == '-')
                source_arg[len++] = var->wildcard;
            const char *bound = var->type.sig;
            size_t bound_len = strlen(bound);
            if (len + bound_len + 1 > sizeof(source_arg)) return -1;
            memcpy(source_arg + len, bound, bound_len + 1);
            len += bound_len;
        }

        if (!generic_arg_contains(S, dp, dnext,
                                  source_arg, source_arg + strlen(source_arg)))
            return 0;

        dp = dnext;
        if (dp < dargs_end && *dp == ',') dp++;
    }

    return dp == dargs_end;
}

static AstTypeRef ext_generic_field_type_ex(Sema *S, const char *view_owner,
                                            const char *view_sig,
                                            const ExternalFieldHit *fh,
                                            int for_write,
                                            int *capture_write_denied) {
    if (capture_write_denied) *capture_write_denied = 0;
    AstTypeRef erased = ty_from_field_desc(S, fh->desc);
    if (!fh->signature || !fh->decl_owner) return erased;

    ExtTypeMap class_map;
    if (!ext_generic_decl_map_with_sig(S, view_owner, view_sig,
                                       fh->decl_owner, &class_map))
        return erased;

    AstTypeRef refined;
    if (generic_sig_parse_type(S, fh->signature, &class_map, NULL,
                               &refined, NULL)) {
        /* Box<? extends T>/Box<?> 的字段是只读捕获：除 null 外不能写入。
           ? super T 仍可按下界 T 写入，因此不在此拒绝。 */
        if (for_write && capture_write_denied) {
            char var_name[64];
            if (generic_sig_var_name(fh->signature, var_name,
                                     sizeof(var_name))) {
                const ExtTypeVar *var =
                    ext_map_find(&class_map, var_name);
                if (var && (var->wildcard == '+' || var->wildcard == '*'))
                    *capture_write_denied = 1;
            }
        }
        return refined;
    }
    return erased;
}

static AstTypeRef ext_generic_field_type(Sema *S, const char *view_owner,
                                         const char *view_sig,
                                         const ExternalFieldHit *fh) {
    return ext_generic_field_type_ex(S, view_owner, view_sig, fh, 0, NULL);
}

/* 泛型方法签名替换：先推断方法自有类型变量，再叠加声明类的类型实参。
   擦除描述符仍用于方法解析和字节码；这里只细化 sema 类型。 */
static void ext_generic_apply_method_ex(Sema *S, const ExternalMethodHit *hit,
                                        const char *view_owner,
                                        const char *view_sig,
                                        AstExpr **args, int argc, AstMethod *m,
                                        const ExtTypeMap *forced) {
    if (!hit || !hit->signature || !m) return;

    ExtTypeMap class_map;
    ext_generic_decl_map_with_sig(S, view_owner, view_sig,
                                  hit->decl_owner, &class_map);

    ExtTypeMap method_map;
    memset(&method_map, 0, sizeof(method_map));
    const char *p = hit->signature;
    generic_sig_collect_formals(p, &method_map);
    p = generic_sig_skip_formals(p);

    /* 多态 lambda/方法引用实参在首轮检查后才能反向确定嵌套返回变量；
       二次解析时用 forced 覆盖这些方法自有变量。 */
    if (forced) {
        for (int fi = 0; fi < forced->count; fi++) {
            const ExtTypeVar *in = &forced->items[fi];
            if (!in->resolved) continue;
            int slot = -1;
            for (int mi = 0; mi < method_map.count; mi++) {
                if (strcmp(method_map.items[mi].name, in->name) == 0) {
                    slot = mi;
                    break;
                }
            }
            if (slot >= 0) {
                method_map.items[slot].type = in->type;
                if (method_map.items[slot].type.cls)
                    method_map.items[slot].type.cls =
                        sema_intern(S, method_map.items[slot].type.cls);
                method_map.items[slot].resolved = in->resolved;
            } else {
                ext_map_put(S, &method_map, in->name, in->type, in->resolved);
            }
        }
    }

    if (*p != '(') return;
    p++;

    const char *param_sig[32];
    int n = 0;
    while (*p && *p != ')' && n < 32) {
        param_sig[n++] = p;
        p = generic_sig_skip_type(p);
    }
    if (*p != ')' || n != m->param_count) return;
    p++;

    for (int i = 0; i < n && i < argc; i++) {
        char var[64];
        if (!generic_sig_var_name(param_sig[i], var, sizeof(var))) continue;
        /* 类类型变量由接收者签名映射，不能被实参推断成方法自有变量；
           否则 Box<? extends String>.set(x) 会按 String 形参放行。 */
        if (ext_map_find(&class_map, var)) continue;
        AstExpr *arg = args[i];
        if (!arg || !is_ref_type(arg->ty) ||
            (arg->ty.kind == AST_TY_OBJECT && !arg->ty.cls))
            continue;

        const ExtTypeVar *existing = ext_map_find(&method_map, var);
        int slot = existing ? (int)(existing - method_map.items) : -1;
        if (slot < 0) {
            if (method_map.count >= 32) continue;
            slot = method_map.count++;
            snprintf(method_map.items[slot].name,
                     sizeof(method_map.items[slot].name), "%s", var);
        }

        ExtTypeVar *bound = &method_map.items[slot];
        if (bound->resolved == 0) {
            bound->type = arg->ty;
            if (bound->type.cls)
                bound->type.cls = sema_intern(S, bound->type.cls);
            bound->resolved = 1;
        } else if (bound->resolved == 1) {
            const char *old_cls = bound->type.cls;
            const char *new_cls = arg->ty.cls;
            int same = bound->type.kind == arg->ty.kind &&
                       ((old_cls == new_cls) ||
                        (old_cls && new_cls && strcmp(old_cls, new_cls) == 0));
            if (!same) bound->resolved = 2;
        }
    }

    for (int i = 0; i < n; i++) {
        AstTypeRef refined;
        if (generic_sig_parse_type(S, param_sig[i], &class_map, &method_map,
                                   &refined, NULL)) {
            int capture_arg = -1;
            char capture = generic_param_capture_info(
                param_sig[i], &class_map, &method_map, 0, &capture_arg);
            if (capture) {
                refined.wildcard_write_denied = 1;
                refined.capture_variance = capture;
                refined.capture_arg_index = capture_arg;
            }
            m->params[i].type = refined;
        }
    }

    AstTypeRef return_type;
    if (generic_sig_parse_type(S, p, &class_map, &method_map,
                               &return_type, NULL)) {
        m->return_type = return_type;
    }
}

static void ext_generic_apply_method(Sema *S, const ExternalMethodHit *hit,
                                     const char *view_owner,
                                     const char *view_sig,
                                     AstExpr **args, int argc, AstMethod *m) {
    ext_generic_apply_method_ex(S, hit, view_owner, view_sig,
                                args, argc, m, NULL);
}

static int poly_expr_inferred_return(const AstExpr *arg, AstTypeRef *out) {
    if (!arg || !out) return 0;
    if (arg->kind == AST_EX_LAMBDA &&
        arg->u.lambda.has_inferred_ret &&
        arg->u.lambda.inferred_ret.kind != AST_TY_VOID) {
        AstTypeRef ret = arg->u.lambda.inferred_ret;
        *out = is_ref_type(ret) ? ret : boxed_type_ref(ret);
        return out->kind != AST_TY_VOID && is_ref_type(*out);
    }
    if (arg->kind == AST_EX_METHOD_REF &&
        arg->u.method_ref.impl_ret.kind != AST_TY_VOID) {
        AstTypeRef ret = arg->u.method_ref.impl_ret;
        *out = is_ref_type(ret) ? ret : boxed_type_ref(ret);
        return out->kind != AST_TY_VOID && is_ref_type(*out);
    }
    return 0;
}

static char *descriptor_replace_return(const char *desc, AstTypeRef ret) {
    if (!desc) return NULL;
    const char *rp = strrchr(desc, ')');
    if (!rp) return dup_text(desc);
    char type_buf[128];
    const char *rd = ty_desc(ret, type_buf, sizeof(type_buf));
    size_t head = (size_t)(rp - desc) + 1;
    size_t tail = strlen(rd);
    char *out = malloc(head + tail + 1);
    if (!out) return NULL;
    memcpy(out, desc, head);
    memcpy(out + head, rd, tail + 1);
    return out;
}

static void poly_expr_refine_return_desc(AstExpr *arg, AstTypeRef ret) {
    if (!arg) return;
    if (arg->kind == AST_EX_LAMBDA) {
        char *next = descriptor_replace_return(
            arg->u.lambda.inst_desc ? arg->u.lambda.inst_desc
                                    : arg->u.lambda.sam_desc,
            ret);
        if (next) {
            free(arg->u.lambda.inst_desc);
            arg->u.lambda.inst_desc = next;
        }
        arg->u.lambda.ret_type = ret;
    } else if (arg->kind == AST_EX_METHOD_REF) {
        char *next = descriptor_replace_return(
            arg->u.method_ref.inst_desc ? arg->u.method_ref.inst_desc
                                        : arg->u.method_ref.sam_desc,
            ret);
        if (next) {
            free(arg->u.method_ref.inst_desc);
            arg->u.method_ref.inst_desc = next;
        }
        arg->u.method_ref.sam_ret = ret;
    }
}

/* 方法自有变量位于函数式实参的嵌套返回位置时（例如 <R> R m(Function<T,R>)），
   首轮只能按上界 Object 检查 lambda；check_args_against 完成后用实际返回类型
   反向绑定 R，并重解析外层方法返回签名与 poly 实参的实例描述符。 */
static void ext_generic_infer_poly_returns(Sema *S,
                                           const ExternalMethodHit *hit,
                                           const char *view_owner,
                                           const char *view_sig,
                                           AstExpr **args, int argc,
                                           AstMethod *m) {
    if (!hit || !hit->signature || !m || argc <= 0) return;

    ExtTypeMap class_map;
    ext_generic_decl_map_with_sig(S, view_owner, view_sig,
                                  hit->decl_owner, &class_map);

    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    const char *p = generic_sig_skip_formals(hit->signature);
    generic_sig_collect_formals(hit->signature, &formals);
    if (*p != '(') return;
    p++;

    const char *param_sig[32];
    int n = 0;
    while (*p && *p != ')' && n < 32) {
        param_sig[n++] = p;
        p = generic_sig_skip_type(p);
    }
    if (*p != ')' || n != m->param_count) return;

    ExtTypeMap forced;
    memset(&forced, 0, sizeof(forced));
    int poly_arg[32];
    int poly_count = 0;

    for (int i = 0; i < n && i < argc; i++) {
        if (!args[i] || !is_poly_expr(args[i])) continue;

        char var[64];
        if (!generic_sig_last_type_var(param_sig[i], var, sizeof(var))) continue;
        if (ext_map_find(&class_map, var)) continue;
        if (!ext_map_find(&formals, var)) continue;

        /* 同一变量若也出现在直接形参位置，普通实参推断优先；嵌套返回推断只补位。 */
        int directly_bound = 0;
        for (int j = 0; j < n && j < argc; j++) {
            char direct[64];
            if (j == i || !args[j] || is_poly_expr(args[j])) continue;
            if (generic_sig_var_name(param_sig[j], direct, sizeof(direct)) &&
                strcmp(direct, var) == 0 && is_ref_type(args[j]->ty)) {
                directly_bound = 1;
                break;
            }
        }
        if (directly_bound) continue;

        AstTypeRef ret;
        if (!poly_expr_inferred_return(args[i], &ret)) continue;

        int slot = -1;
        for (int fi = 0; fi < forced.count; fi++) {
            if (strcmp(forced.items[fi].name, var) == 0) {
                slot = fi;
                break;
            }
        }
        if (slot < 0) {
            if (forced.count >= 32) continue;
            slot = forced.count++;
            memset(&forced.items[slot], 0, sizeof(forced.items[slot]));
            snprintf(forced.items[slot].name,
                     sizeof(forced.items[slot].name), "%s", var);
            forced.items[slot].type = ret;
            if (forced.items[slot].type.cls)
                forced.items[slot].type.cls =
                    sema_intern(S, forced.items[slot].type.cls);
            forced.items[slot].resolved = 1;
        } else if (forced.items[slot].resolved == 1) {
            forced.items[slot].type =
                join_lambda_return(forced.items[slot].type, ret);
            if (forced.items[slot].type.kind == AST_TY_VOID)
                forced.items[slot].resolved = 2;
        }

        if (poly_count < 32) poly_arg[poly_count++] = i;
    }

    if (forced.count == 0) return;
    for (int fi = 0; fi < forced.count; fi++) {
        if (forced.items[fi].resolved != 1) return;
    }

    ext_generic_apply_method_ex(S, hit, view_owner, view_sig,
                               args, argc, m, &forced);

    /* 二次 apply 只更新 AstMethod 形参/返回；lambda/method_ref 自身的
       instantiatedMethodType 返回段仍需同步，否则桥接描述符会停留在 Object。 */
    for (int i = 0; i < poly_count; i++) {
        AstTypeRef ret;
        if (poly_expr_inferred_return(args[poly_arg[i]], &ret))
            poly_expr_refine_return_desc(args[poly_arg[i]], ret);
    }
}

/* ---------- 外部接口抽象方法实现完整性 ---------- */

typedef struct {
    char *root;   /* 本编译单元直接实现的外部接口（限定查找起点） */
    char *owner;  /* 抽象方法的声明接口 */
    char *name;
    char *desc;
} ExtIfaceReq;

static void ext_iface_req_free(ExtIfaceReq *req) {
    if (!req) return;
    free(req->root);
    free(req->owner);
    free(req->name);
    free(req->desc);
}

static int ext_read_class(Sema *S, const char *name, ClassFile *cf,
                          uint8_t **bytes) {
    *bytes = NULL;
    memset(cf, 0, sizeof(*cf));
    if (!name) return -1;
    size_t len = 0;
    if (cp_read_class(S->classpath, name, bytes, &len) != 0) return -1;
    if (!*bytes) return -1;
    if (cf_read(*bytes, len, cf) != 0) {
        free(*bytes);
        *bytes = NULL;
        return -1;
    }
    return 0;
}

static int ext_iface_req_contains(const ExtIfaceReq *reqs, int count,
                                  const char *owner, const char *name,
                                  const char *desc) {
    for (int i = 0; i < count; i++) {
        if (reqs[i].owner && reqs[i].name && reqs[i].desc &&
            strcmp(reqs[i].owner, owner) == 0 &&
            strcmp(reqs[i].name, name) == 0 &&
            strcmp(reqs[i].desc, desc) == 0)
            return 1;
    }
    return 0;
}

static int ext_iface_collect_abstract(Sema *S, const char *iface, int depth,
                                      const char *root,
                                      ExtIfaceReq **reqs, int *count, int *cap) {
    if (depth > 32 || !iface) return 0;
    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, iface, &cf, &bytes) != 0) return 0;

    for (uint16_t i = 0; i < cf.methods_count; i++) {
        const MethodInfo *mi = &cf.methods[i];
        if (!(mi->access_flags & ACC_ABSTRACT) || (mi->access_flags & ACC_STATIC))
            continue;
        const char *nm = cf_utf8(&cf, mi->name_index);
        const char *ds = cf_utf8(&cf, mi->desc_index);
        if (!nm || !ds || nm[0] == '<') continue;
        if (ext_iface_req_contains(*reqs, *count, iface, nm, ds)) continue;

        if (*count >= *cap) {
            int ncap = *cap ? *cap * 2 : 8;
            ExtIfaceReq *nreq = realloc(*reqs, (size_t)ncap * sizeof(*nreq));
            if (!nreq) {
                cf_free(&cf);
                free(bytes);
                return -1;
            }
            *reqs = nreq;
            *cap = ncap;
        }
        ExtIfaceReq *r = &(*reqs)[*count];
        memset(r, 0, sizeof(*r));
        r->root = dup_text(root);
        r->owner = dup_text(iface);
        r->name = dup_text(nm);
        r->desc = dup_text(ds);
        if (!r->root || !r->owner || !r->name || !r->desc) {
            ext_iface_req_free(r);
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        (*count)++;
    }

    char (*parents)[256] = NULL;
    int n = (int)cf.interfaces_count;
    if (n > 0) {
        parents = calloc((size_t)n, sizeof(*parents));
        if (!parents) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(&cf, cf.interfaces[i]);
            if (p) {
                strncpy(parents[i], p, sizeof(parents[i]) - 1);
                parents[i][sizeof(parents[i]) - 1] = 0;
            }
        }
    }
    cf_free(&cf);
    free(bytes);

    for (int i = 0; i < n; i++) {
        if (!parents[i][0]) continue;
        if (ext_iface_collect_abstract(S, parents[i], depth + 1, root,
                                       reqs, count, cap) != 0) {
            free(parents);
            return -1;
        }
    }
    free(parents);
    return 0;
}

/* 外部接口之间的 extends 子类型判断（只看接口继承图）。 */
static int ext_iface_is_subtype(Sema *S, const char *sub, const char *sup,
                                int depth) {
    if (depth > 32 || !sub || !sup) return 0;
    if (strcmp(sub, sup) == 0) return 1;

    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, sub, &cf, &bytes) != 0) return 0;

    int result = 0;
    for (uint16_t i = 0; i < cf.interfaces_count; i++) {
        const char *p = cf_cp_class_name_at(&cf, cf.interfaces[i]);
        if (p && (strcmp(p, sup) == 0 ||
                  ext_iface_is_subtype(S, p, sup, depth + 1))) {
            result = 1;
            break;
        }
    }
    cf_free(&cf);
    free(bytes);
    return result;
}

typedef struct {
    char *owner; /* 显式声明该默认方法的接口 */
    char *name;
    char *desc;
} ExtDefaultMethod;

static void ext_default_method_free(ExtDefaultMethod *m) {
    if (!m) return;
    free(m->owner);
    free(m->name);
    free(m->desc);
}

static int ext_default_contains(const ExtDefaultMethod *defs, int count,
                               const char *owner, const char *name,
                               const char *desc) {
    for (int i = 0; i < count; i++) {
        if (defs[i].owner && defs[i].name && defs[i].desc &&
            strcmp(defs[i].owner, owner) == 0 &&
            strcmp(defs[i].name, name) == 0 &&
            strcmp(defs[i].desc, desc) == 0)
            return 1;
    }
    return 0;
}

/* 只收集每个接口 class 文件中显式声明的非 static、非 private 具体方法；
   父接口中的默认实现由递归进入父接口时收集，避免把继承方法重复算成多个来源。 */
static int ext_iface_collect_defaults(Sema *S, const char *iface, int depth,
                                      ExtDefaultMethod **defs, int *count,
                                      int *cap) {
    if (depth > 32 || !iface) return 0;
    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, iface, &cf, &bytes) != 0) return 0;

    for (uint16_t i = 0; i < cf.methods_count; i++) {
        const MethodInfo *mi = &cf.methods[i];
        uint16_t bad = ACC_ABSTRACT | ACC_STATIC | ACC_PRIVATE;
        if (mi->access_flags & bad) continue;
        const char *nm = cf_utf8(&cf, mi->name_index);
        const char *ds = cf_utf8(&cf, mi->desc_index);
        if (!nm || !ds || nm[0] == '<') continue;
        if (ext_default_contains(*defs, *count, iface, nm, ds)) continue;

        if (*count >= *cap) {
            int ncap = *cap ? *cap * 2 : 8;
            ExtDefaultMethod *next =
                realloc(*defs, (size_t)ncap * sizeof(*next));
            if (!next) {
                cf_free(&cf);
                free(bytes);
                return -1;
            }
            *defs = next;
            *cap = ncap;
        }
        ExtDefaultMethod *d = &(*defs)[*count];
        memset(d, 0, sizeof(*d));
        d->owner = dup_text(iface);
        d->name = dup_text(nm);
        d->desc = dup_text(ds);
        if (!d->owner || !d->name || !d->desc) {
            ext_default_method_free(d);
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        (*count)++;
    }

    char (*parents)[256] = NULL;
    int n = (int)cf.interfaces_count;
    if (n > 0) {
        parents = calloc((size_t)n, sizeof(*parents));
        if (!parents) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(&cf, cf.interfaces[i]);
            if (p) {
                strncpy(parents[i], p, sizeof(parents[i]) - 1);
                parents[i][sizeof(parents[i]) - 1] = 0;
            }
        }
    }
    cf_free(&cf);
    free(bytes);

    for (int i = 0; i < n; i++) {
        if (!parents[i][0]) continue;
        if (ext_iface_collect_defaults(S, parents[i], depth + 1,
                                       defs, count, cap) != 0) {
            free(parents);
            return -1;
        }
    }
    free(parents);
    return 0;
}

/* 按 JVMS “极大特化”语义过滤同名同描述符默认方法：若候选 j 的接口是候选 i
   的子接口，则 i 被 j 覆盖；若某个子接口重新声明为 abstract，父接口默认实现
   也不再作为可继承默认候选。返回剩余极大候选数量。 */
static int ext_default_maximal(const ExtDefaultMethod *defs, int count,
                               const ExtIfaceReq *reqs, int req_count,
                               Sema *S, const char *name, const char *desc,
                               int *indices, int cap) {
    int n = 0;
    for (int i = 0; i < count; i++) {
        if (strcmp(defs[i].name, name) != 0 ||
            strcmp(defs[i].desc, desc) != 0)
            continue;

        int overridden = 0;
        for (int r = 0; r < req_count; r++) {
            if (strcmp(reqs[r].name, name) == 0 &&
                strcmp(reqs[r].desc, desc) == 0 &&
                ext_iface_is_subtype(S, reqs[r].owner, defs[i].owner, 0)) {
                overridden = 1;
                break;
            }
        }
        if (overridden) continue;

        int shadowed = 0;
        for (int j = 0; j < count; j++) {
            if (i == j || strcmp(defs[j].name, name) != 0 ||
                strcmp(defs[j].desc, desc) != 0)
                continue;
            int abstract_j = 0;
            for (int r = 0; r < req_count; r++) {
                if (strcmp(reqs[r].name, name) == 0 &&
                    strcmp(reqs[r].desc, desc) == 0 &&
                    ext_iface_is_subtype(S, reqs[r].owner, defs[j].owner, 0)) {
                    abstract_j = 1;
                    break;
                }
            }
            if (!abstract_j &&
                ext_iface_is_subtype(S, defs[j].owner, defs[i].owner, 0)) {
                shadowed = 1;
                break;
            }
        }
        if (!shadowed && n < cap) indices[n++] = i;
    }
    return n;
}

/* 外部父类链上是否有具体实例方法（外部父类可能实现了某个外部接口）。 */
static int ext_super_has_concrete(Sema *S, const char *super_name,
                                  const char *name, const char *desc,
                                  int depth) {
    if (depth > 32 || !super_name || strcmp(super_name, "java/lang/Object") == 0)
        return 0;
    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, super_name, &cf, &bytes) != 0) return 0;

    int found = 0;
    for (uint16_t i = 0; i < cf.methods_count; i++) {
        const MethodInfo *mi = &cf.methods[i];
        const char *nm = cf_utf8(&cf, mi->name_index);
        const char *ds = cf_utf8(&cf, mi->desc_index);
        if (!nm || !ds || strcmp(nm, name) != 0 || strcmp(ds, desc) != 0)
            continue;
        if (!(mi->access_flags & (ACC_ABSTRACT | ACC_STATIC))) found = 1;
        break;
    }

    char next[256] = {0};
    if (!found) {
        const char *sn = cf_cp_class_name_at(&cf, cf.super_class);
        if (sn) {
            strncpy(next, sn, sizeof(next) - 1);
            next[sizeof(next) - 1] = 0;
        }
    }
    cf_free(&cf);
    free(bytes);

    if (found) return 1;
    return next[0] ? ext_super_has_concrete(S, next, name, desc, depth + 1) : 0;
}

/* 外部父类链自身 implements 的接口也属于具体子类必须满足的接口集合。 */
static int ext_super_collect_ifaces(Sema *S, const char *super_name, int depth,
                                    ExtIfaceReq **reqs, int *count, int *cap,
                                    ExtDefaultMethod **defs, int *dcount,
                                    int *dcap) {
    if (depth > 32 || !super_name || strcmp(super_name, "java/lang/Object") == 0)
        return 0;
    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, super_name, &cf, &bytes) != 0) return 0;

    char (*ifaces)[256] = NULL;
    int n = (int)cf.interfaces_count;
    if (n > 0) {
        ifaces = calloc((size_t)n, sizeof(*ifaces));
        if (!ifaces) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(&cf, cf.interfaces[i]);
            if (p) {
                strncpy(ifaces[i], p, sizeof(ifaces[i]) - 1);
                ifaces[i][sizeof(ifaces[i]) - 1] = 0;
            }
        }
    }

    char next[256] = {0};
    const char *sn = cf_cp_class_name_at(&cf, cf.super_class);
    if (sn) {
        strncpy(next, sn, sizeof(next) - 1);
        next[sizeof(next) - 1] = 0;
    }
    cf_free(&cf);
    free(bytes);

    for (int i = 0; i < n; i++) {
        if (!ifaces[i][0]) continue;
        if (ext_iface_collect_abstract(S, ifaces[i], 0, ifaces[i],
                                       reqs, count, cap) != 0 ||
            ext_iface_collect_defaults(S, ifaces[i], 0,
                                       defs, dcount, dcap) != 0) {
            free(ifaces);
            return -1;
        }
    }
    free(ifaces);
    return next[0] ? ext_super_collect_ifaces(S, next, depth + 1,
                                              reqs, count, cap,
                                              defs, dcount, dcap)
                   : 0;
}

/* 具体类必须实现其直接/传递外部接口中的抽象方法；本地类链或外部父类中的
   具体实现、以及子接口提供的默认方法均可满足。 */
static int check_external_iface_impls(Sema *S, int ci) {
    if (ci < 0 || ci >= S->class_count) return 0;
    const AstClass *cl = S->classes[ci].decl;
    if (!cl || cl->is_interface || cl->is_abstract) return 0;

    ExtIfaceReq *reqs = NULL;
    int count = 0, cap = 0;
    ExtDefaultMethod *defs = NULL;
    int dcount = 0, dcap = 0;
    int *max_idx = NULL;
    const char *external_super = NULL;
    int guard = 0;
    int rc = 0;

    for (int c = ci; c >= 0 && guard++ <= S->class_count;
         c = S->classes[c].super) {
        const ClassInfo *info = &S->classes[c];
        const AstClass *k = info->decl;
        if (!k) break;
        if (info->super < 0 && k->super_name && k->super_name[0])
            external_super = k->super_name;

        for (int j = 0; j < k->iface_count; j++) {
            const char *iname = k->ifaces[j];
            if (!iname || class_index(S, iname) >= 0) continue;
            if (ext_iface_collect_abstract(S, iname, 0, iname, &reqs,
                                          &count, &cap) != 0 ||
                ext_iface_collect_defaults(S, iname, 0, &defs,
                                           &dcount, &dcap) != 0) {
                fail_at(S, cl->line, cl->col, "out of memory");
                rc = -1;
                goto done;
            }
        }
    }

    if (external_super &&
        ext_super_collect_ifaces(S, external_super, 0, &reqs, &count, &cap,
                                 &defs, &dcount, &dcap) != 0) {
        fail_at(S, cl->line, cl->col, "out of memory");
        rc = -1;
        goto done;
    }

    max_idx = malloc((size_t)(dcount > 0 ? dcount : 1) * sizeof(*max_idx));
    if (!max_idx) {
        fail_at(S, cl->line, cl->col, "out of memory");
        rc = -1;
        goto done;
    }

    /* 先检查跨接口默认方法冲突。类自身或外部父类的具体方法会覆盖接口默认实现，
       因此此时不再要求多个默认候选之间存在唯一极大特化者。 */
    for (int i = 0; i < dcount && rc == 0; i++) {
        int first = 1;
        for (int j = 0; j < i; j++) {
            if (strcmp(defs[j].name, defs[i].name) == 0 &&
                strcmp(defs[j].desc, defs[i].desc) == 0) {
                first = 0;
                break;
            }
        }
        if (!first) continue;

        AstMethod tmp;
        if (external_desc_to_ast_method(S, defs[i].desc, ACC_PUBLIC, &tmp) != 0)
            continue;
        tmp.name = defs[i].name;

        int overridden = has_concrete_impl(S, ci, &tmp);
        if (!overridden && external_super) {
            overridden = ext_super_has_concrete(S, external_super,
                                                defs[i].name, defs[i].desc, 0);
        }
        if (!overridden) {
            int n = ext_default_maximal(defs, dcount, reqs, count, S,
                                        defs[i].name, defs[i].desc,
                                        max_idx, dcount);
            if (n > 1) {
                char sig[160];
                method_sig_text(&tmp, sig, sizeof(sig));
                char msg[512];
                snprintf(msg, sizeof(msg),
                         "%s inherits unrelated defaults for %s from %s and %s",
                         cl->name, sig, defs[max_idx[0]].owner,
                         defs[max_idx[1]].owner);
                fail_at(S, cl->line, cl->col, msg);
                rc = -1;
            }
        }
        free(tmp.params);
    }

    for (int i = 0; i < count && rc == 0; i++) {
        AstMethod tmp;
        if (external_desc_to_ast_method(S, reqs[i].desc, ACC_PUBLIC, &tmp) != 0)
            continue;
        tmp.name = reqs[i].name; /* 仅借用，external_desc_to_ast_method 不持有方法名 */
        int implemented = has_concrete_impl(S, ci, &tmp);
        if (!implemented && external_super) {
            implemented = ext_super_has_concrete(S, external_super,
                                                 reqs[i].name, reqs[i].desc, 0);
        }
        if (!implemented) {
            int n = ext_default_maximal(defs, dcount, reqs, count, S,
                                        reqs[i].name, reqs[i].desc,
                                        max_idx, dcount);
            if (n > 0) implemented = 1;
        }
        if (!implemented) {
            char sig[160];
            method_sig_text(&tmp, sig, sizeof(sig));
            char msg[384];
            snprintf(msg, sizeof(msg),
                     "%s is not abstract and does not override abstract method "
                     "%s in %s",
                     cl->name, sig, reqs[i].owner);
            fail_at(S, cl->line, cl->col, msg);
            rc = -1;
        }
        free(tmp.params);
    }

done:
    free(max_idx);
    for (int i = 0; i < dcount; i++) ext_default_method_free(&defs[i]);
    free(defs);
    for (int i = 0; i < count; i++) ext_iface_req_free(&reqs[i]);
    free(reqs);
    return rc;
}

/* 校验外部构造器的访问权限与实参；成功时 *out_desc 接管 hit.desc。 */
static int check_args_against(Sema *S, AstExpr **args, int arg_count,
                              const AstMethod *callee, int line, int col);

static int check_external_ctor_call(Sema *S, const char *owner, AstExpr **args,
                                    int argc, int line, int col, int reject_abstract,
                                    char **out_desc, int *pack_from,
                                    AstTypeRef *pack_elem) {
    if (pack_from) *pack_from = -1;
    if (pack_elem) *pack_elem = ast_ty_builtin(AST_TY_VOID);
    ExternalMethodHit hit;
    if (resolve_external_ctor(S, owner, args, argc, &hit) != 0) {
        char msg[192];
        snprintf(msg, sizeof(msg), "no suitable constructor in '%s'", owner ? owner : "?");
        fail_at(S, line, col, msg);
        return -1;
    }
    if (reject_abstract && (hit.owner_flags & (ACC_INTERFACE | ACC_ABSTRACT))) {
        char msg[224];
        snprintf(msg, sizeof(msg), "%s is abstract; cannot be instantiated", owner);
        fail_at(S, line, col, msg);
        external_method_hit_free(&hit);
        return -1;
    }
    char ctor_what[256];
    snprintf(ctor_what, sizeof(ctor_what), "%s()", owner ? owner : "?");
    if (access_check(S, hit.access, hit.decl_owner, ctor_what, line, col) != 0) {
        external_method_hit_free(&hit);
        return -1;
    }
    AstMethod tmp;
    if (external_desc_to_ast_method(S, hit.desc, hit.flags, &tmp) != 0) {
        fail_at(S, line, col, "no suitable constructor");
        external_method_hit_free(&hit);
        return -1;
    }
    if (check_args_against(S, args, argc, &tmp, line, col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    if (check_checked_exception_names(S, hit.throws_names, hit.throws_count,
                                      line, col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    if (pack_from && pack_elem) {
        *pack_from = varargs_pack_start(S, &tmp, args, argc, pack_elem);
    }
    free(tmp.params);
    free(hit.decl_owner);
    for (int i = 0; i < hit.throws_count; i++) free(hit.throws_names[i]);
    free(hit.throws_names);
    *out_desc = hit.desc;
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

/* 接收者其实是本编译单元里的类名时，这是限定静态调用 Foo.bar()。 */
static int try_unit_static_call(Sema *S, AstExpr *e) {
    if (!e || e->kind != AST_EX_CALL || !e->u.call.receiver || e->u.call.owner) {
        return 0;
    }
    AstExpr *recv = e->u.call.receiver;
    if (recv->kind != AST_EX_NAME || !recv->u.name.name) return 0;
    const char *owner = recv->u.name.name;
    const char *matched = NULL;
    for (int i = 0; i < S->class_count; i++) {
        const char *cn = S->classes[i].decl ? S->classes[i].decl->name : NULL;
        if (!cn) continue;
        if (strcmp(cn, owner) == 0) { matched = cn; break; }
        const char *slash = strrchr(cn, '/');
        const char *simple = slash ? slash + 1 : cn;
        if (strcmp(simple, owner) == 0) {
            if (matched && strcmp(matched, cn) != 0) { matched = NULL; break; }
            matched = cn;
            continue;
        }
        const char *dollar = strrchr(cn, '$');
        if (dollar && strcmp(dollar + 1, owner) == 0) {
            if (matched && strcmp(matched, cn) != 0) { matched = NULL; break; }
            matched = cn;
        }
    }
    if (!matched) return 0;                                /* 不是本单元的类 */
    if (locals_find(&S->locals, owner) >= 0) return 0;     /* 被局部变量遮蔽 */
    FieldRef fr;
    if (field_lookup(S, S->cls->name, owner, &fr)) return 0; /* 被字段遮蔽 */
    e->u.call.owner = dup_text(matched);
    if (!e->u.call.owner) {
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    e->u.call.receiver = NULL;
    return 1;
}

/* 简单名 → 导入表中的二进制类名（单类型导入 / 按需导入 / 隐式 java.lang）。 */
static const char *sema_lookup_imported_type(Sema *S, const char *simple,
                                             char *buf, size_t cap) {
    if (!S || !S->program || !simple || !simple[0]) return NULL;
    if (strchr(simple, '/') || strchr(simple, '.')) return NULL;
    const AstProgram *p = S->program;
    for (int i = 0; i < p->import_count; i++) {
        const AstImport *im = &p->imports[i];
        if (!im || !im->name || im->is_static || im->is_wildcard) continue;
        const char *dot = strrchr(im->name, '.');
        const char *last = dot ? dot + 1 : im->name;
        if (strcmp(last, simple) != 0) continue;
        size_t k = 0;
        for (const char *q = im->name; *q && k + 1 < cap; q++)
            buf[k++] = (*q == '.') ? '/' : *q;
        buf[k] = 0;
        if (cp_has_class(S->classpath, buf)) return buf;
    }
    for (int i = 0; i < p->import_count; i++) {
        const AstImport *im = &p->imports[i];
        if (!im || !im->name || im->is_static || !im->is_wildcard) continue;
        size_t k = 0;
        for (const char *q = im->name; *q && k + 1 < cap; q++)
            buf[k++] = (*q == '.') ? '/' : *q;
        if (k + strlen(simple) + 2 >= cap) continue;
        buf[k++] = '/';
        strcpy(buf + k, simple);
        if (cp_has_class(S->classpath, buf)) return buf;
    }
    if (strlen(simple) + 12 < cap) {
        snprintf(buf, cap, "java/lang/%s", simple);
        if (cp_has_class(S->classpath, buf)) return buf;
    }
    return NULL;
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
    if (class_index(S, owner) >= 0) return 0;
    if (locals_find(&S->locals, owner) >= 0) return 0;
    {
        FieldRef fr;
        if (field_lookup(S, S->cls->name, owner, &fr)) return 0;
    }
    char resolved[512];
    if (!cp_has_class(S->classpath, owner)) {
        const char *b = sema_lookup_imported_type(S, owner, resolved,
                                                  sizeof(resolved));
        if (b) owner = b;
    }
    if (!cp_has_class(S->classpath, owner)) return 0;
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
static AstTypeRef catch_common_type(Sema *S, const AstCatch *c) {
    if (!c || c->type_count <= 0 || !c->type_names || !c->type_names[0]) {
        return ast_ty_object("java/lang/Throwable");
    }
    AstTypeRef acc = ast_ty_object(c->type_names[0]);
    for (int i = 1; i < c->type_count; i++) {
        if (!c->type_names[i]) continue;
        acc = reference_lub_type(S, acc, ast_ty_object(c->type_names[i]));
    }
    return acc;
}

static int validate_catch_types(Sema *S, AstCatch *c) {
    for (int i = 0; i < c->type_count; i++) {
        AstTypeRef ti = ast_ty_object(c->type_names[i]);
        if (!type_is_throwable(S, ti)) {
            fail_at(S, c->line, c->col,
                    "catch type must be a Throwable subtype");
            return -1;
        }
    }
    for (int i = 0; i < c->type_count; i++) {
        AstTypeRef ti = ast_ty_object(c->type_names[i]);
        for (int j = i + 1; j < c->type_count; j++) {
            AstTypeRef tj = ast_ty_object(c->type_names[j]);
            if (strcmp(c->type_names[i], c->type_names[j]) == 0 ||
                ty_assignable(S, ti, tj) || ty_assignable(S, tj, ti)) {
                fail_at(S, c->line, c->col,
                        "Alternatives in a multi-catch statement cannot be related by subclassing");
                return -1;
            }
        }
    }
    return 0;
}

static int is_checked_exception_type(Sema *S, AstTypeRef t) {
    if (t.kind != AST_TY_OBJECT || !t.cls) return 0;
    /* 调用方已确认该类型是 Throwable（源码 throw/throws 校验，或外部方法的
       Exceptions 属性）；RuntimeException / Error 子树之外一律按受检异常处理。 */
    if (binary_is_subtype_named(S, t.cls, "java/lang/RuntimeException", 0) ||
        binary_is_subtype_named(S, t.cls, "RuntimeException", 0))
        return 0;
    if (binary_is_subtype_named(S, t.cls, "java/lang/Error", 0) ||
        binary_is_subtype_named(S, t.cls, "Error", 0))
        return 0;
    return 1;
}

/* 异常是否被当前方法 throws 子句或外层 try 的某个 catch 吸收。 */
static int exception_handled_type(Sema *S, AstTypeRef ex) {
    if (ex.kind != AST_TY_OBJECT || !ex.cls) return 1;
    for (int ti = S->try_depth - 1; ti >= 0; ti--) {
        const AstCatch *cs = S->try_ctx[ti].catches;
        int n = S->try_ctx[ti].count;
        for (int ci = 0; ci < n; ci++) {
            for (int k = 0; k < cs[ci].type_count; k++) {
                const char *tn = cs[ci].type_names[k];
                if (!tn) continue;
                if (binary_is_subtype_named(S, ex.cls, tn, 0))
                    return 1;
            }
        }
    }
    if (S->method) {
        for (int i = 0; i < S->method->throws_count; i++) {
            const char *tn = S->method->throws_names[i];
            if (!tn) continue;
            if (binary_is_subtype_named(S, ex.cls, tn, 0)) return 1;
        }
    }
    return 0;
}

static int check_checked_exception_type(Sema *S, AstTypeRef t, int line, int col) {
    if (!is_checked_exception_type(S, t)) return 0;
    if (exception_handled_type(S, t)) return 0;
    char msg[256];
    snprintf(msg, sizeof(msg),
             "unreported exception %s; must be caught or declared to be thrown",
             t.cls ? t.cls : "?");
    fail_at(S, line, col, msg);
    return -1;
}

static int check_checked_exception_names(Sema *S, char **names, int count,
                                         int line, int col) {
    for (int i = 0; i < count; i++) {
        if (!names || !names[i]) continue;
        AstTypeRef t = ast_ty_object(names[i]);
        if (check_checked_exception_type(S, t, line, col) != 0) return -1;
    }
    return 0;
}

static int check_ast_method_throws(Sema *S, const AstMethod *m, int line, int col) {
    if (!m) return 0;
    return check_checked_exception_names(S, m->throws_names, m->throws_count,
                                         line, col);
}

/* TWR 隐式 close() 的受检异常传播检查。rt 里的 AutoCloseable 类文件暂未写
   Exceptions 属性，因此对声明 owner 为 AutoCloseable 且无异常表的情况
   按 JLS 语义补回 throws Exception。 */
static int check_resource_close_throws(Sema *S, AstTypeRef rt, int line, int col) {
    if (rt.kind != AST_TY_OBJECT || !rt.cls) return 0;
    int ci = class_index(S, rt.cls);
    if (ci >= 0) {
        MethodRef mr;
        if (method_lookup(S, rt.cls, "close", NULL, 0, &mr))
            return check_ast_method_throws(S, mr.method, line, col);
        return 0;
    }
    ExternalMethodHit hit;
    if (resolve_external_instance_method(S, rt.cls, "close", NULL, 0, &hit) == 0) {
        int rc = 0;
        if (hit.throws_count > 0) {
            rc = check_checked_exception_names(S, hit.throws_names,
                                               hit.throws_count, line, col);
        } else if (hit.decl_owner &&
                   strcmp(hit.decl_owner, "java/lang/AutoCloseable") == 0) {
            rc = check_checked_exception_type(S, ast_ty_object("java/lang/Exception"),
                                              line, col);
        }
        external_method_hit_free(&hit);
        return rc;
    }
    return 0;
}

static int type_is_autocloseable(Sema *S, AstTypeRef t) {
    if (!is_ref_type(t)) return 0;
    if (t.kind != AST_TY_OBJECT || !t.cls) return 0;
    if (class_index(S, t.cls) < 0 && !cp_has_class(S->classpath, t.cls))
        return 0;
    return binary_is_subtype_named(S, t.cls, "java/lang/AutoCloseable", 0) ||
           binary_is_subtype_named(S, t.cls, "AutoCloseable", 0);
}

static int resolve_stmt(Sema *S, AstStmt *s);
static int resolve_block(Sema *S, AstBlock *b, int push_scope);

static int resolve_expr(Sema *S, AstExpr *e) {
    if (!e || S->failed) return S->failed ? -1 : 0;
    switch (e->kind) {
        case AST_EX_INT:
            e->ty = ast_ty_builtin(AST_TY_INT);
            return 0;
        case AST_EX_CHAR:
            e->ty = ast_ty_builtin(AST_TY_CHAR);
            return 0;
        case AST_EX_LONG:
            e->ty = ast_ty_builtin(AST_TY_LONG);
            return 0;
        case AST_EX_FLOAT:
            e->ty = ast_ty_builtin(AST_TY_FLOAT);
            return 0;
        case AST_EX_DOUBLE:
            e->ty = ast_ty_builtin(AST_TY_DOUBLE);
            return 0;
        case AST_EX_BOOL:
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return 0;
        case AST_EX_STRING:
            e->ty = ast_ty_builtin(AST_TY_STRING);
            return 0;
        case AST_EX_NULL:
            e->ty = ast_ty_object(NULL);
            return 0;
        case AST_EX_CLASS_LIT: {
            /* parser 暂存源类型名（可带 [] 后缀）；这里规范成 JVM 二进制名 */
            const char *src = e->u.class_lit.binary_name;
            if (!src) {
                fail_at(S, e->line, e->col, "invalid class literal");
                return -1;
            }
            int dims = 0;
            size_t len = strlen(src);
            while (len >= 2 && src[len - 2] == '[' && src[len - 1] == ']') {
                dims++;
                len -= 2;
                if (dims > 3) {
                    fail_at(S, e->line, e->col, "4D array class literal not supported");
                    return -1;
                }
            }
            char base[256];
            if (len == 0 || len >= sizeof(base)) {
                fail_at(S, e->line, e->col, "invalid class literal");
                return -1;
            }
            memcpy(base, src, len);
            base[len] = 0;

            char elem[256];
            int is_ref = 0;
            if (strcmp(base, "int") == 0) {
                strcpy(elem, "I");
            } else if (strcmp(base, "long") == 0) {
                strcpy(elem, "J");
            } else if (strcmp(base, "float") == 0) {
                strcpy(elem, "F");
            } else if (strcmp(base, "double") == 0) {
                strcpy(elem, "D");
            } else if (strcmp(base, "boolean") == 0) {
                strcpy(elem, "Z");
            } else if (strcmp(base, "byte") == 0) {
                strcpy(elem, "B");
            } else if (strcmp(base, "char") == 0) {
                strcpy(elem, "C");
            } else if (strcmp(base, "short") == 0) {
                strcpy(elem, "S");
            } else if (strcmp(base, "void") == 0) {
                if (dims != 0) {
                    fail_at(S, e->line, e->col, "void array class literal is illegal");
                    return -1;
                }
                strcpy(elem, "V");
            } else if (strcmp(base, "String") == 0 ||
                       strcmp(base, "java/lang/String") == 0) {
                strcpy(elem, "java/lang/String");
                is_ref = 1;
            } else if (strcmp(base, "Object") == 0 ||
                       strcmp(base, "java/lang/Object") == 0) {
                strcpy(elem, "java/lang/Object");
                is_ref = 1;
            } else if (strchr(base, '/')) {
                /* 名称解析阶段已按 classpath 归一过的二进制类名；数组维已在上面剥离。 */
                if (strlen(base) >= sizeof(elem)) {
                    fail_at(S, e->line, e->col, "class literal name too long");
                    return -1;
                }
                strcpy(elem, base);
                is_ref = 1;
            } else if (ast_find_class(S->program, base) ||
                       (S->cls && S->cls->name && strcmp(S->cls->name, base) == 0)) {
                if (strlen(base) >= sizeof(elem)) {
                    fail_at(S, e->line, e->col, "type name too long");
                    return -1;
                }
                strcpy(elem, base);
                is_ref = 1;
            } else {
                fail_at(S, e->line, e->col, "unknown type in class literal");
                return -1;
            }

            char out[512];
            size_t at = 0;
            for (int d = 0; d < dims; d++) {
                if (at + 1 >= sizeof(out)) {
                    fail_at(S, e->line, e->col, "class literal name too long");
                    return -1;
                }
                out[at++] = '[';
            }
            if (is_ref && dims > 0) {
                if (at + strlen(elem) + 3 >= sizeof(out)) {
                    fail_at(S, e->line, e->col, "class literal name too long");
                    return -1;
                }
                out[at++] = 'L';
                memcpy(out + at, elem, strlen(elem));
                at += strlen(elem);
                out[at++] = ';';
                out[at] = 0;
            } else if (is_ref && dims == 0) {
                if (strlen(elem) >= sizeof(out)) {
                    fail_at(S, e->line, e->col, "class literal name too long");
                    return -1;
                }
                strcpy(out, elem);
            } else {
                if (at + strlen(elem) + 1 >= sizeof(out)) {
                    fail_at(S, e->line, e->col, "class literal name too long");
                    return -1;
                }
                memcpy(out + at, elem, strlen(elem) + 1);
            }
            free(e->u.class_lit.binary_name);
            e->u.class_lit.binary_name = dup_text(out);
            if (!e->u.class_lit.binary_name) {
                fail_at(S, e->line, e->col, "out of memory");
                return -1;
            }
            e->ty = ast_ty_object("java/lang/Class");
            return 0;
        }
        case AST_EX_CAST: {
            if (resolve_expr(S, e->u.typeop.operand) != 0) return -1;
            /* 基本类型强转保留关键字；引用强转规范成二进制名 */
            AstType ignored_kind;
            if (primitive_type_from_name(e->u.typeop.type_name, &ignored_kind)) {
                return 0;
            }
            char *bin = NULL;
            if (resolve_binary_type_name(S, e->u.typeop.type_name, e->line, e->col,
                                         &bin) != 0) {
                return -1;
            }
            free(e->u.typeop.type_name);
            e->u.typeop.type_name = bin;
            e->ty = ast_ty_object(e->u.typeop.type_name);
            return 0;
        }
        case AST_EX_INSTANCEOF: {
            if (resolve_expr(S, e->u.typeop.operand) != 0) return -1;
            char *bin = NULL;
            if (resolve_binary_type_name(S, e->u.typeop.type_name, e->line, e->col,
                                         &bin) != 0) {
                return -1;
            }
            free(e->u.typeop.type_name);
            e->u.typeop.type_name = bin;
            return 0;
        }
        case AST_EX_NAME: {
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx >= 0) {
                e->u.name.is_field = 0;
                e->ty = S->locals.types[idx];
                lambda_note_local(S, idx);
                return 0;
            }
            FieldRef fr;
            if (!field_lookup(S, S->cls->name, e->u.name.name, &fr)) {
                /* 非 static 成员内部类：按词法外层类查找字段，改写为
                   this.this$0.<field>。 */
                const AstClass *ac = S->cls;
                if (ac && ac->outer_name && !ac->is_local &&
                    !ac->is_static_nested) {
                    FieldRef ofr;
                    if (field_lookup(S, ac->outer_name, e->u.name.name, &ofr)) {
                        char *fname = e->u.name.name; /* 转移给外层字段访问 */
                        AstExpr *th = ast_alloc_expr();
                        AstExpr *o = ast_alloc_expr();
                        if (!th || !o) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        th->kind = AST_EX_NAME;
                        th->line = e->line;
                        th->col = e->col;
                        th->u.name.name = dup_text("this");
                        o->kind = AST_EX_FIELD;
                        o->line = e->line;
                        o->col = e->col;
                        o->u.field.object = th;
                        o->u.field.name = dup_text("this$0");
                        e->kind = AST_EX_FIELD;
                        e->u.field.object = o;
                        e->u.field.name = fname;
                        if (!th->u.name.name || !o->u.field.name) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        if (resolve_expr(S, e) != 0) return -1;
                        return 0;
                    }
                }
                fail_at(S, e->line, e->col, "undeclared variable");
                return -1;
            }
            if (access_check(S, fr.field->access, fr.owner->name,
                             e->u.name.name, e->line, e->col) != 0) {
                return -1;
            }
            if (!fr.field->is_static) {
                if ((!S->method && !S->in_instance_field_init) ||
                    (S->method && S->method->is_static)) {
                    fail_at(S, e->line, e->col, "instance field in static context");
                    return -1;
                }
                e->u.name.is_field = 2;
                lambda_note_this(S);
            } else {
                e->u.name.is_field = 1;
                /* 记下声明类：接口常量被实现类继承时，getstatic 的 owner
                   必须是真正声明它的接口，否则初始化的是错的类型 */
                e->u.name.owner = dup_text(fr.owner->name);
                if (!e->u.name.owner) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return -1;
                }
            }
            e->ty = fr.field->type;
            return 0;
        }
        case AST_EX_SUPER:
            /* super 的类型就是直接父类：方法/字段解析都从父类开始找 */
            lambda_note_this(S);
            e->ty = ast_ty_object(S->cls && S->cls->super_name ? S->cls->super_name
                                                               : "java/lang/Object");
            return 0;
        case AST_EX_IFACE_SUPER:
            /* I.super 的静态类型就是 I；合法性在调用点检查（JLS 15.12.1） */
            lambda_note_this(S);
            e->ty = ast_ty_object(e->u.iface_super);
            return 0;
        case AST_EX_NEW_OBJECT: {
            const char *cls = e->u.new_object.cls;
            if (!cls) {
                fail_at(S, e->line, e->col, "unknown class in object creation");
                return -1;
            }
            if (class_index(S, cls) < 0) {
                if (!cp_has_class(S->classpath, cls)) {
                    fail_at(S, e->line, e->col, "unknown class in object creation");
                    return -1;
                }
            } else if (check_instantiable(S, cls, e->line, e->col) != 0) {
                return -1;
            }
            for (int i = 0; i < e->u.new_object.arg_count; i++) {
                if (resolve_expr(S, e->u.new_object.args[i]) != 0) return -1;
            }
            int ci = class_index(S, cls);
            if (ci >= 0 && S->classes[ci].decl &&
                S->classes[ci].decl->is_local &&
                S->classes[ci].decl->capture_count > 0) {
                const AstClass *ld = S->classes[ci].decl;
                for (int k = 0; k < ld->capture_count; k++) {
                    AstExpr *capv = ast_alloc_expr();
                    if (!capv) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    capv->kind = AST_EX_NAME;
                    capv->line = e->line;
                    capv->col = e->col;
                    capv->u.name.name = dup_text(ld->capture_names[k]);
                    if (!capv->u.name.name) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    int n = e->u.new_object.arg_count;
                    AstExpr **na = realloc(e->u.new_object.args,
                                           (size_t)(n + 1) * sizeof(*na));
                    if (!na) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    e->u.new_object.args = na;
                    memmove(&na[1], &na[0], (size_t)n * sizeof(*na));
                    na[0] = capv;
                    e->u.new_object.arg_count = n + 1;
                    if (resolve_expr(S, capv) != 0) return -1;
                }
            }
            if (ci >= 0 && S->classes[ci].decl &&
                S->classes[ci].decl->outer_name &&
                !S->classes[ci].decl->is_local &&
                !S->classes[ci].decl->is_static_nested) {
                /* 成员内部类构造器隐式首参是外层实例：qualifier 优先，否则 this */
                AstExpr *outer = e->u.new_object.qualifier;
                e->u.new_object.qualifier = NULL;
                if (!outer) {
                    outer = ast_alloc_expr();
                    if (!outer) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    outer->kind = AST_EX_NAME;
                    outer->line = e->line;
                    outer->col = e->col;
                    outer->u.name.name = dup_text("this");
                    if (!outer->u.name.name) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                }
                int n = e->u.new_object.arg_count;
                AstExpr **na = realloc(e->u.new_object.args,
                                       (size_t)(n + 1) * sizeof(*na));
                if (!na) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return -1;
                }
                e->u.new_object.args = na;
                memmove(&na[1], &na[0], (size_t)n * sizeof(*na));
                na[0] = outer;
                e->u.new_object.arg_count = n + 1;
                if (resolve_expr(S, outer) != 0) return -1;
            }
            return 0;
        }
        case AST_EX_FIELD: {
            /* Type.NAME：限定类型名访问静态字段（接口常量也是这条路） */
            AstExpr *obj = e->u.field.object;
            if (obj && obj->kind == AST_EX_NAME && obj->u.name.name &&
                locals_find(&S->locals, obj->u.name.name) < 0 &&
                class_index(S, obj->u.name.name) >= 0) {
                FieldRef sfr;
                if (field_lookup(S, obj->u.name.name, e->u.field.name, &sfr) &&
                    sfr.field->is_static) {
                    if (access_check(S, sfr.field->access, sfr.owner->name,
                                     e->u.field.name, e->line, e->col) != 0) {
                        return -1;
                    }
                    e->u.field.is_static = 1;
                    free(e->u.field.decl_owner);
                    e->u.field.decl_owner = dup_text(sfr.owner->name);
                    if (!e->u.field.decl_owner) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    e->ty = sfr.field->type;
                    return 0;
                }
            }
            if (obj && obj->kind == AST_EX_NAME && obj->u.name.name &&
                locals_find(&S->locals, obj->u.name.name) < 0 &&
                class_index(S, obj->u.name.name) < 0) {
                FieldRef self_fr;
                int self_field = field_lookup(S, S->cls->name, obj->u.name.name,
                                              &self_fr);
                if (!self_field && cp_has_class(S->classpath, obj->u.name.name)) {
                    ExternalFieldHit fh;
                    if (resolve_external_field(S, obj->u.name.name,
                                               e->u.field.name, &fh) == 0) {
                        if (!fh.is_static) {
                            external_field_hit_free(&fh);
                            fail_at(S, e->line, e->col,
                                    "instance field in static context");
                            return -1;
                        }
                        if (access_check(S, fh.access, fh.decl_owner,
                                         e->u.field.name, e->line, e->col) != 0) {
                            external_field_hit_free(&fh);
                            return -1;
                        }
                        e->u.field.is_static = 1;
                        e->ty = ext_generic_field_type(S, obj->u.name.name, NULL, &fh);
                        free(e->u.field.decl_owner);
                        free(e->u.field.desc);
                        e->u.field.decl_owner = dup_text(fh.decl_owner);
                        e->u.field.desc = dup_text(fh.desc);
                        external_field_hit_free(&fh);
                        if (!e->u.field.decl_owner) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        return 0;
                    }
                    char msg[160];
                    snprintf(msg, sizeof(msg), "unknown static field '%s'",
                             e->u.field.name ? e->u.field.name : "?");
                    fail_at(S, e->line, e->col, msg);
                    return -1;
                }
            }
            if (resolve_expr(S, e->u.field.object) != 0) return -1;
            AstTypeRef ot = e->u.field.object->ty;
            FieldRef fr;
            if (ot.kind == AST_TY_OBJECT && ot.cls &&
                class_index(S, ot.cls) < 0) {
                ExternalFieldHit fh;
                if (resolve_external_field(S, ot.cls, e->u.field.name, &fh) != 0) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                             e->u.field.name ? e->u.field.name : "?");
                    fail_at(S, e->line, e->col, msg);
                    return -1;
                }
                if (fh.is_static) {
                    external_field_hit_free(&fh);
                    fail_at(S, e->line, e->col,
                            "static field accessed through instance");
                    return -1;
                }
                if (access_check(S, fh.access, fh.decl_owner,
                                 e->u.field.name, e->line, e->col) != 0) {
                    external_field_hit_free(&fh);
                    return -1;
                }
                e->ty = ext_generic_field_type(S, ot.cls, ot.sig, &fh);
                free(e->u.field.decl_owner);
                free(e->u.field.desc);
                e->u.field.decl_owner = dup_text(fh.decl_owner);
                e->u.field.desc = dup_text(fh.desc);
                external_field_hit_free(&fh);
                if (!e->u.field.decl_owner) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return -1;
                }
                return 0;
            }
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
            if (access_check(S, fr.field->access, fr.owner->name,
                             e->u.field.name, e->line, e->col) != 0) {
                return -1;
            }
            e->ty = fr.field->type;
            e->u.field.decl_owner = dup_text(fr.owner->name);
            return 0;
        }
        case AST_EX_ASSIGN: {
            AstExpr *lhs = e->u.assign.lhs;
            if (resolve_expr(S, lhs) != 0) return -1;
            if (lhs->kind == AST_EX_NAME && lhs->u.name.is_field == 0) {
                int idx = locals_find(&S->locals, lhs->u.name.name);
                if (idx >= 0) {
                    if (S->locals.finals[idx]) {
                        fail_at(S, e->line, e->col,
                                "cannot assign a value to final variable");
                        return -1;
                    }
                    note_local_assign(S, idx);
                }
            } else if (lhs->kind == AST_EX_NAME && S->cls) {
                FieldRef fr;
                if (field_lookup(S, S->cls->name, lhs->u.name.name, &fr)) {
                    if (check_final_field_write(S, e->line, e->col, &fr) != 0)
                        return -1;
                }
            } else if (lhs->kind == AST_EX_FIELD && lhs->u.field.is_static &&
                       lhs->u.field.decl_owner) {
                FieldRef fr;
                if (class_index(S, lhs->u.field.decl_owner) >= 0 &&
                    field_lookup(S, lhs->u.field.decl_owner,
                                 lhs->u.field.name, &fr)) {
                    if (check_final_field_write(S, e->line, e->col, &fr) != 0)
                        return -1;
                }
            }
            if (resolve_expr(S, e->u.assign.rhs) != 0) return -1;
            return 0;
        }
        case AST_EX_ARRAY_INIT:
            for (int i = 0; i < e->u.array_init.count; i++) {
                if (resolve_expr(S, e->u.array_init.items[i]) != 0) return -1;
            }
            return 0;
        case AST_EX_SWITCH: {
            S->switch_expr_depth++;
            int rc = resolve_stmt(S, e->u.switch_expr.stmt);
            S->switch_expr_depth--;
            return rc;
        }
        case AST_EX_NEG:
        case AST_EX_BITNOT:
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
        case AST_EX_COND:
            if (resolve_expr(S, e->u.cond.cond) != 0) return -1;
            if (resolve_expr(S, e->u.cond.then_expr) != 0) return -1;
            return resolve_expr(S, e->u.cond.else_expr);
        case AST_EX_INCDEC:
            return resolve_expr(S, e->u.incdec.operand);
        case AST_EX_CALL:
            if (e->u.call.receiver) {
                int unit = try_unit_static_call(S, e);
                if (unit < 0) return -1;
                if (!unit) {
                    int ext = try_external_static_call(S, e);
                    if (ext < 0) return -1;
                }
            } else if (!e->u.call.owner) {
                /* 无限定名调用可能靠隐式 this；保守地记下 this 捕获 */
                lambda_note_this(S);
            }
            if (e->u.call.receiver && resolve_expr(S, e->u.call.receiver) != 0) {
                return -1;
            }
            for (int i = 0; i < e->u.call.arg_count; i++) {
                if (resolve_expr(S, e->u.call.args[i]) != 0) return -1;
            }
            return 0;
        case AST_EX_LAMBDA: {
            /* 形参先以语法类型入栈（未写类型为 VOID，typecheck 时按 SAM 补全）；
               base_count 用来判断 body 里哪些名字来自外围。 */
            int base = S->locals.count;
            if (S->lambda_depth >= (int)(sizeof(S->lambdas) / sizeof(S->lambdas[0]))) {
                fail_at(S, e->line, e->col, "lambda nesting too deep");
                return -1;
            }
            if (scope_push(S, S->locals.count) != 0) return -1;
            for (int i = 0; i < e->u.lambda.param_count; i++) {
                if (locals_add(S, e->u.lambda.param_names[i],
                               e->u.lambda.param_types[i], e->line, e->col) < 0) {
                    scope_pop(S);
                    return -1;
                }
            }
            S->lambdas[S->lambda_depth].node = e;
            S->lambdas[S->lambda_depth].base_count = base;
            S->lambda_depth++;
            int rc = 0;
            for (int i = 0; i < e->u.lambda.body_count; i++) {
                if (resolve_stmt(S, &e->u.lambda.body_items[i]) != 0) {
                    rc = -1;
                    break;
                }
            }
            S->lambda_depth--;
            scope_pop(S);
            return rc;
        }
        case AST_EX_METHOD_REF: {
            /* 裸名字先按类型处理；若它是局部/字段/this，则改写成接收者表达式 */
            if (e->u.method_ref.is_type && e->u.method_ref.type_name) {
                const char *name = e->u.method_ref.type_name;
                int is_value = strcmp(name, "this") == 0 ||
                               strcmp(name, "super") == 0;
                if (!is_value) {
                    if (locals_find(&S->locals, name) >= 0) {
                        is_value = 1;
                    } else {
                        FieldRef fr;
                        if (field_lookup(S, S->cls->name, name, &fr)) is_value = 1;
                    }
                }
                if (is_value) {
                    AstExpr *recv = ast_alloc_expr();
                    if (!recv) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    recv->kind = AST_EX_NAME;
                    recv->line = e->line;
                    recv->col = e->col;
                    recv->u.name.name = dup_text(name);
                    if (!recv->u.name.name) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    e->u.method_ref.is_type = 0;
                    e->u.method_ref.receiver = recv;
                    if (resolve_expr(S, recv) != 0) return -1;
                    {
                        int lidx = locals_find(&S->locals, name);
                        if (lidx >= 0) note_efinal_capture(S, lidx, e);
                    }
                }
            } else if (e->u.method_ref.receiver) {
                if (resolve_expr(S, e->u.method_ref.receiver) != 0) return -1;
                AstExpr *recv = e->u.method_ref.receiver;
                if (recv->kind == AST_EX_NAME && recv->u.name.name) {
                    int lidx = locals_find(&S->locals, recv->u.name.name);
                    if (lidx >= 0) note_efinal_capture(S, lidx, e);
                }
            }
            return 0;
        }
        case AST_EX_NEW_ARRAY:
            if (e->u.new_array.size &&
                resolve_expr(S, e->u.new_array.size) != 0) return -1;
            if (e->u.new_array.size2 &&
                resolve_expr(S, e->u.new_array.size2) != 0) return -1;
            if (e->u.new_array.size3 &&
                resolve_expr(S, e->u.new_array.size3) != 0) return -1;
            if (e->u.new_array.init &&
                resolve_expr(S, e->u.new_array.init) != 0) return -1;
            /* 结果类型与 type_of 对齐，供后续字段/调用解析 */
            {
                int d = e->u.new_array.dims;
                switch (e->u.new_array.elem_type.kind) {
                    case AST_TY_INT:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_INT_ARRAY3
                                                      : (d >= 2 ? AST_TY_INT_ARRAY2
                                                                : AST_TY_INT_ARRAY));
                        break;
                    case AST_TY_LONG:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_LONG_ARRAY3
                                                      : (d >= 2 ? AST_TY_LONG_ARRAY2
                                                                : AST_TY_LONG_ARRAY));
                        break;
                    case AST_TY_FLOAT:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_FLOAT_ARRAY3
                                                      : (d >= 2 ? AST_TY_FLOAT_ARRAY2
                                                                : AST_TY_FLOAT_ARRAY));
                        break;
                    case AST_TY_DOUBLE:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_DOUBLE_ARRAY3
                                                      : (d >= 2 ? AST_TY_DOUBLE_ARRAY2
                                                                : AST_TY_DOUBLE_ARRAY));
                        break;
                    case AST_TY_BYTE:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_BYTE_ARRAY3
                                                      : (d >= 2 ? AST_TY_BYTE_ARRAY2
                                                                : AST_TY_BYTE_ARRAY));
                        break;
                    case AST_TY_CHAR:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_CHAR_ARRAY3
                                                      : (d >= 2 ? AST_TY_CHAR_ARRAY2
                                                                : AST_TY_CHAR_ARRAY));
                        break;
                    case AST_TY_SHORT:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_SHORT_ARRAY3
                                                      : (d >= 2 ? AST_TY_SHORT_ARRAY2
                                                                : AST_TY_SHORT_ARRAY));
                        break;
                    case AST_TY_STRING:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_STRING_ARRAY3
                                                      : (d >= 2 ? AST_TY_STRING_ARRAY2
                                                                : AST_TY_STRING_ARRAY));
                        break;
                    case AST_TY_OBJECT: {
                        const char *comp = e->u.new_array.elem_type.cls;
                        if (!comp) comp = "java/lang/Object";
                        if (strcmp(comp, "java/lang/String") == 0)
                            e->ty = ast_ty_builtin(d >= 3 ? AST_TY_STRING_ARRAY3
                                                          : (d >= 2 ? AST_TY_STRING_ARRAY2
                                                                    : AST_TY_STRING_ARRAY));
                        else
                            e->ty = ast_ty_ref_array(comp, d >= 3 ? 3 : (d >= 2 ? 1 : 0));
                        break;
                    }
                    default:
                        e->ty = ast_ty_builtin(AST_TY_VOID);
                        break;
                }
            }
            return 0;
        case AST_EX_ARRAY_LOAD:
            if (resolve_expr(S, e->u.at.array) != 0) return -1;
            if (resolve_expr(S, e->u.at.index) != 0) return -1;
            if (ast_ty_is_array(e->u.at.array->ty))
                e->ty = ast_ty_element(e->u.at.array->ty);
            return 0;
        default:
            fail_at(S, e->line, e->col, "unsupported expression");
            return -1;
    }
}

/* 模式 instanceof：收集条件为真/假时必定绑定的模式变量并登记到当前作用域。 */
static int declare_pattern_local(Sema *S, AstExpr *e) {
    if (!e || !e->u.typeop.pattern_name || !e->u.typeop.type_name) return 0;
    AstTypeRef t = ast_ty_object(e->u.typeop.type_name);
    if (locals_add(S, e->u.typeop.pattern_name, t, e->line, e->col) < 0)
        return -1;
    S->locals.finals[S->locals.count - 1] = 1;
    return 0;
}

static int declare_true_patterns(Sema *S, AstExpr *e) {
    if (!e) return 0;
    if (e->kind == AST_EX_LOGIC && e->u.logic.op == AST_LOGI_AND) {
        if (declare_true_patterns(S, e->u.logic.lhs) != 0) return -1;
        return declare_true_patterns(S, e->u.logic.rhs);
    }
    if (e->kind == AST_EX_INSTANCEOF)
        return declare_pattern_local(S, e);
    return 0;
}

static int declare_false_patterns(Sema *S, AstExpr *e) {
    if (!e) return 0;
    if (e->kind == AST_EX_NOT)
        return declare_true_patterns(S, e->u.operand);
    return 0;
}

static int resolve_stmt(Sema *S, AstStmt *s) {
    if (!s || S->failed) return S->failed ? -1 : 0;
    switch (s->kind) {
        case AST_ST_PRINT:
        case AST_ST_RETURN:
        case AST_ST_EXPR:
            return s->expr ? resolve_expr(S, s->expr) : 0;
        case AST_ST_DECL:
            if (resolve_expr(S, s->expr) != 0) return -1;
            if (locals_add(S, s->name, s->type, s->line, s->col) < 0) return -1;
            return 0;
        case AST_ST_ASSIGN: {
            int idx = locals_find(&S->locals, s->name);
            if (idx >= 0) {
                s->name_is_field = 0;
                s->type = S->locals.types[idx];
                note_local_assign(S, idx);
                return resolve_expr(S, s->expr);
            }
            FieldRef fr;
            if (!field_lookup(S, S->cls->name, s->name, &fr)) {
                fail_at(S, s->line, s->col, "assignment to undeclared variable");
                return -1;
            }
            if (access_check(S, fr.field->access, fr.owner->name, s->name,
                             s->line, s->col) != 0) {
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
        case AST_ST_FIELD_STORE: {
            /* Type.NAME = v：限定类型名写静态字段 */
            AstExpr *obj = s->object;
            if (obj && obj->kind == AST_EX_NAME && obj->u.name.name &&
                locals_find(&S->locals, obj->u.name.name) < 0 &&
                class_index(S, obj->u.name.name) >= 0) {
                FieldRef sfr;
                if (field_lookup(S, obj->u.name.name, s->name, &sfr) &&
                    sfr.field->is_static) {
                    if (access_check(S, sfr.field->access, sfr.owner->name,
                                     s->name, s->line, s->col) != 0) {
                        return -1;
                    }
                    s->name_is_field = 1;
                    s->field_owner = dup_text(sfr.owner->name);
                    s->type = sfr.field->type;
                    s->object = NULL;
                    return resolve_expr(S, s->expr);
                }
            }
            if (obj && obj->kind == AST_EX_NAME && obj->u.name.name &&
                locals_find(&S->locals, obj->u.name.name) < 0 &&
                class_index(S, obj->u.name.name) < 0) {
                FieldRef self_fr;
                int self_field = field_lookup(S, S->cls->name, obj->u.name.name,
                                              &self_fr);
                if (!self_field && cp_has_class(S->classpath, obj->u.name.name)) {
                    ExternalFieldHit fh;
                    if (resolve_external_field(S, obj->u.name.name,
                                               s->name, &fh) == 0) {
                        if (!fh.is_static) {
                            external_field_hit_free(&fh);
                            fail_at(S, s->line, s->col,
                                    "instance field in static context");
                            return -1;
                        }
                        if (access_check(S, fh.access, fh.decl_owner,
                                         s->name, s->line, s->col) != 0) {
                            external_field_hit_free(&fh);
                            return -1;
                        }
                        if (fh.is_final) {
                            external_field_hit_free(&fh);
                            fail_at(S, s->line, s->col,
                                    "cannot assign a value to final variable");
                            return -1;
                        }
                        s->name_is_field = 1;
                        s->type = ext_generic_field_type(S, obj->u.name.name, NULL, &fh);
                        free(s->field_owner);
                        free(s->field_desc);
                        s->field_owner = dup_text(fh.decl_owner);
                        s->field_desc = dup_text(fh.desc);
                        external_field_hit_free(&fh);
                        s->object = NULL;
                        if (!s->field_owner) {
                            fail_at(S, s->line, s->col, "out of memory");
                            return -1;
                        }
                        return resolve_expr(S, s->expr);
                    }
                    fail_at(S, s->line, s->col, "unknown static field");
                    return -1;
                }
            }
            if (resolve_expr(S, s->object) != 0) return -1;
            AstTypeRef ot = s->object->ty;
            if (ot.kind == AST_TY_OBJECT && ot.cls &&
                class_index(S, ot.cls) < 0) {
                ExternalFieldHit fh;
                if (resolve_external_field(S, ot.cls, s->name, &fh) != 0) {
                    fail_at(S, s->line, s->col, "unknown instance field");
                    return -1;
                }
                if (fh.is_static) {
                    external_field_hit_free(&fh);
                    fail_at(S, s->line, s->col,
                            "static field accessed through instance");
                    return -1;
                }
                if (access_check(S, fh.access, fh.decl_owner, s->name,
                                 s->line, s->col) != 0) {
                    external_field_hit_free(&fh);
                    return -1;
                }
                if (fh.is_final) {
                    external_field_hit_free(&fh);
                    fail_at(S, s->line, s->col,
                            "cannot assign a value to final variable");
                    return -1;
                }
                s->name_is_field = 2;
                s->type = ext_generic_field_type(S, ot.cls, ot.sig, &fh);
                free(s->field_owner);
                free(s->field_desc);
                s->field_owner = dup_text(fh.decl_owner);
                s->field_desc = dup_text(fh.desc);
                external_field_hit_free(&fh);
                if (!s->field_owner) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                return resolve_expr(S, s->expr);
            }
            FieldRef fr;
            if (ot.kind == AST_TY_OBJECT &&
                field_lookup(S, ot.cls, s->name, &fr) &&
                access_check(S, fr.field->access, fr.owner->name, s->name,
                             s->line, s->col) != 0) {
                return -1;
            }
            return resolve_expr(S, s->expr);
        }
        case AST_ST_CTOR_CALL: {
            /* 位置合法性已由 normalize_ctors 保证；这里只拦「非构造器里写
               super(...)/this(...)」这种语法上合法、语义上非法的用法 */
            if (!S->method || !S->method->is_ctor) {
                fail_at(S, s->line, s->col,
                        s->is_super
                            ? "call to super must be first statement in constructor"
                            : "call to this must be first statement in constructor");
                return -1;
            }
            for (int i = 0; i < s->arg_count; i++) {
                if (resolve_expr(S, s->args[i]) != 0) return -1;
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
            if (s->index2) {
                if (!ast_ty_is_array(s->type)) {
                    fail_at(S, s->line, s->col, "too many array dimensions in assignment");
                    return -1;
                }
                s->type = ast_ty_element(s->type);
            }
            if (s->index3) {
                if (!ast_ty_is_array(s->type)) {
                    fail_at(S, s->line, s->col, "too many array dimensions in assignment");
                    return -1;
                }
                s->type = ast_ty_element(s->type);
            }
            if (resolve_expr(S, s->index) != 0) return -1;
            if (s->index2 && resolve_expr(S, s->index2) != 0) return -1;
            if (s->index3 && resolve_expr(S, s->index3) != 0) return -1;
            return resolve_expr(S, s->expr);
        }
        case AST_ST_BREAK:
            return check_break_continue(S, s, 0);
        case AST_ST_CONTINUE:
            return check_break_continue(S, s, 1);
        case AST_ST_LABEL:
            if (!s->labeled_stmt) {
                fail_at(S, s->line, s->col, "missing labeled statement");
                return -1;
            }
            if (control_label_push(S, s->label, stmt_is_loop_target(s->labeled_stmt),
                                   s->line, s->col) != 0) return -1;
            {
                int rc = resolve_stmt(S, s->labeled_stmt);
                control_label_pop(S);
                return rc;
            }
        case AST_ST_SWITCH:
            if (resolve_expr(S, s->expr) != 0) return -1;
            S->switch_depth++;
            for (int i = 0; i < s->case_count; i++) {
                for (int k = 0; k < s->cases[i].label_count; k++) {
                    if (s->cases[i].labels && s->cases[i].labels[k] &&
                        resolve_expr(S, s->cases[i].labels[k]) != 0) {
                        S->switch_depth--;
                        return -1;
                    }
                }
                if (!s->cases[i].labels && s->cases[i].label &&
                    resolve_expr(S, s->cases[i].label) != 0) {
                    S->switch_depth--;
                    return -1;
                }
                if (resolve_block(S, &s->cases[i].body, 1) != 0) {
                    S->switch_depth--;
                    return -1;
                }
            }
            S->switch_depth--;
            return 0;
        case AST_ST_YIELD:
            if (S->switch_expr_depth <= 0) {
                fail_at(S, s->line, s->col, "yield outside switch expression");
                return -1;
            }
            return resolve_expr(S, s->expr);
        case AST_ST_FOREACH: {
            if (resolve_expr(S, s->expr) != 0) return -1;
            if (scope_push(S, S->locals.count) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (locals_add(S, s->name, s->type, s->line, s->col) < 0) {
                scope_pop(S);
                return -1;
            }
            S->loop_depth++;
            int rc = resolve_block(S, &s->then_block, 1);
            S->loop_depth--;
            scope_pop(S);
            return rc;
        }
        case AST_ST_LOCAL_CLASS:
            /* 类体已由 parser 提升为独立 AstClass 并进入编译单元类表，
               这里只是声明位置的占位语句，运行期无动作。 */
            return 0;
        case AST_ST_IF: {
            if (resolve_expr(S, s->expr) != 0) return -1;
            int if_mark = S->locals.count;
            if (scope_push(S, if_mark) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (declare_true_patterns(S, s->expr) != 0) {
                scope_pop(S);
                return -1;
            }
            if (resolve_block(S, &s->then_block, 1) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            if (s->else_block.count > 0) {
                if (scope_push(S, if_mark) != 0) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                if (declare_false_patterns(S, s->expr) != 0) {
                    scope_pop(S);
                    return -1;
                }
                if (resolve_block(S, &s->else_block, 1) != 0) {
                    scope_pop(S);
                    return -1;
                }
                scope_pop(S);
            }
            return 0;
        }
        case AST_ST_WHILE: {
            if (resolve_expr(S, s->expr) != 0) return -1;
            S->loop_depth++;
            int rc = resolve_block(S, &s->then_block, 1);
            S->loop_depth--;
            return rc;
        }
        case AST_ST_DO: {
            S->loop_depth++;
            int rc = resolve_block(S, &s->then_block, 1);
            S->loop_depth--;
            if (rc != 0) return rc;
            return resolve_expr(S, s->expr);
        }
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
            S->loop_depth++;
            if (resolve_block(S, &s->for_body, 1) != 0) {
                S->loop_depth--;
                scope_pop(S);
                return -1;
            }
            S->loop_depth--;
            if (s->for_update && resolve_stmt(S, s->for_update) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            return 0;
        }
        case AST_ST_THROW:
            return resolve_expr(S, s->expr);
        case AST_ST_SYNC:
            if (resolve_expr(S, s->expr) != 0) return -1;
            return resolve_block(S, &s->then_block, 1);
        case AST_ST_TRY: {
            int has_res = s->resource_count > 0;
            if (has_res && scope_push(S, S->locals.count) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (has_res) {
                for (int i = 0; i < s->resource_count; i++) {
                    AstResource *r = &s->resources[i];
                    if (r->is_var_ref) {
                        if (locals_find(&S->locals, r->var_name) < 0) {
                            fail_at(S, r->line, r->col, "undefined resource variable");
                            scope_pop(S);
                            return -1;
                        }
                        continue;
                    }
                    if (resolve_expr(S, r->init) != 0) {
                        scope_pop(S);
                        return -1;
                    }
                    if (locals_add(S, r->var_name, r->type, r->line, r->col) < 0) {
                        scope_pop(S);
                        return -1;
                    }
                    S->locals.finals[S->locals.count - 1] = 1;
                }
            }
            int trc = resolve_block(S, &s->try_block, 1);
            if (has_res) scope_pop(S);
            if (trc != 0) return trc;
            for (int i = 0; i < s->catch_count; i++) {
                AstCatch *c = &s->catches[i];
                if (scope_push(S, S->locals.count) != 0) {
                    fail_at(S, c->line, c->col, "out of memory");
                    return -1;
                }
                AstTypeRef ety = catch_common_type(S, c);
                if (locals_add(S, c->var_name, ety, c->line, c->col) < 0) {
                    scope_pop(S);
                    return -1;
                }
                if (resolve_block(S, &c->body, 0) != 0) {
                    scope_pop(S);
                    return -1;
                }
                scope_pop(S);
            }
            if (s->has_finally && resolve_block(S, &s->finally_block, 1) != 0) return -1;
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
    S->loop_depth = 0;
    S->switch_depth = 0;
    S->label_count = 0;
    efinal_reset(S);
    if (init_method_params(S, m) != 0) return -1;
    if (resolve_block(S, &m->body, 1) != 0) return -1;
    return check_efinal_captures(S);
}

static int pass_resolve(Sema *S, AstClass *cl) {
    S->cls = cl;
    if (check_field_table(S, cl) != 0) return -1;
    /* 字段初值在无 locals 环境下解析 */
    locals_reset(S);
    S->method = NULL;
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        if (!f->init) continue;
        S->in_instance_field_init = !f->is_static;
        int r = resolve_expr(S, f->init);
        S->in_instance_field_init = 0;
        if (r != 0) return -1;
    }
    for (int i = 0; i < cl->method_count; i++) {
        if (resolve_method(S, &cl->methods[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- Typecheck ---------- */

static AstTypeRef type_of(Sema *S, AstExpr *e);
static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

/* 条件实参在重载查找前只解析条件和非条件叶子；嵌套条件同样保留 VOID，
   等外层候选形参确定后由 type_of_expected 递归下传目标类型。 */
static int prepare_cond_arg_types(Sema *S, AstExpr *cond) {
    if (!cond || cond->kind != AST_EX_COND) return -1;

    type_of(S, cond->u.cond.cond);
    if (S->failed) return -1;

    AstExpr *branches[2] = {
        cond->u.cond.then_expr,
        cond->u.cond.else_expr,
    };
    for (int i = 0; i < 2; i++) {
        AstExpr *branch = branches[i];
        if (!branch) return -1;
        if (branch->kind == AST_EX_COND) {
            if (prepare_cond_arg_types(S, branch) != 0) return -1;
        } else {
            type_of(S, branch);
            if (S->failed) return -1;
        }
    }

    /* 整个条件表达式的 lub 等候选形参确定后再合并。 */
    cond->ty = ast_ty_builtin(AST_TY_VOID);
    return 0;
}

/* 调用/构造器实参在重载查找前的类型收集。普通表达式得到独立类型；lambda、
   方法引用和顶层条件表达式保留 VOID，等候选方法形参确定后做目标推断。 */
static int prepare_call_arg_types(Sema *S, AstExpr **args, int arg_count) {
    for (int i = 0; i < arg_count; i++) {
        if (!args[i]) continue;
        if (is_poly_expr(args[i])) {
            args[i]->ty = ast_ty_builtin(AST_TY_VOID);
            continue;
        }
        if (args[i]->kind == AST_EX_COND) {
            if (prepare_cond_arg_types(S, args[i]) != 0) return -1;
            continue;
        }
        type_of(S, args[i]);
        if (S->failed) return -1;
    }
    return 0;
}

/* 方法访问检查：错误信息里带 javac 那样的括号（'m()' has private access in A） */
static int method_access_check(Sema *S, AstExpr *call, const char *decl_cls, int access) {
    char what[192];
    snprintf(what, sizeof(what), "%s()", call->u.call.name ? call->u.call.name : "?");
    return access_check(S, access, decl_cls, what, call->line, call->col);
}

static int typecheck_stmt(Sema *S, AstStmt *s);
static int typecheck_block(Sema *S, AstBlock *b, int push_scope);
static int forbid_ret_break_block(Sema *S, const AstBlock *b);

static int check_args_against(Sema *S, AstExpr **args, int arg_count,
                              const AstMethod *callee, int line, int col) {
    /* 多态实参（lambda / 方法引用）此时才拿到目标类型 */
    if (callee && callee->param_count == arg_count) {
        for (int i = 0; i < arg_count; i++) {
            if (is_poly_expr(args[i]) || is_deferred_cond_arg(args[i])) {
                type_of_expected(S, args[i], callee->params[i].type);
                if (S->failed) return -1;
            }
        }
    } else if (callee && callee->is_varargs && callee->param_count >= 1 &&
               arg_count >= callee->param_count - 1) {
        int fixed = callee->param_count - 1;
        for (int i = 0; i < fixed && i < arg_count; i++) {
            if (is_poly_expr(args[i]) || is_deferred_cond_arg(args[i])) {
                type_of_expected(S, args[i], callee->params[i].type);
                if (S->failed) return -1;
            }
        }
        AstTypeRef elem = ast_ty_element(callee->params[fixed].type);
        for (int i = fixed; i < arg_count; i++) {
            if (is_poly_expr(args[i]) || is_deferred_cond_arg(args[i])) {
                type_of_expected(S, args[i], elem);
                if (S->failed) return -1;
            }
        }
    }
    if (callee) {
        int va = callee->is_varargs && callee->param_count >= 1;
        int fixed = va ? callee->param_count - 1 : callee->param_count;
        AstTypeRef va_elem = va
            ? ast_ty_element(callee->params[callee->param_count - 1].type)
            : ast_ty_builtin(AST_TY_VOID);
        for (int i = 0; i < arg_count; i++) {
            if (!args[i] || is_poly_expr(args[i])) continue;
            AstTypeRef want;
            if (i < fixed) {
                want = callee->params[i].type;
            } else if (va && va_elem.kind != AST_TY_VOID) {
                want = va_elem;
            } else {
                break;
            }
            if (want.wildcard_write_denied &&
                args[i]->kind != AST_EX_NULL) {
                fail_at(S, args[i]->line, args[i]->col,
                        "cannot assign argument to wildcard-parameterized parameter");
                return -1;
            }
            if (numeric_category(want) >= 0 &&
                numeric_category(args[i]->ty) >= 0 &&
                !invocation_numeric_allowed(want, args[i]->ty)) {
                fail_at(S, args[i]->line, args[i]->col,
                        "possible lossy conversion; required explicit cast");
                return -1;
            }
        }
    }
    if (params_applicable(S, callee, args, arg_count)) {
        for (int i = 0; i < arg_count; i++) {
            if (!is_poly_expr(args[i]) &&
                adapt_invocation_expr(S, &args[i], callee->params[i].type) != 0) {
                return -1;
            }
        }
        return 0;
    }
    if (params_applicable_varargs_pack(S, callee, args, arg_count)) {
        int fixed = callee->param_count - 1;
        AstTypeRef elem = ast_ty_element(callee->params[fixed].type);
        for (int i = 0; i < fixed && i < arg_count; i++) {
            if (!is_poly_expr(args[i]) &&
                adapt_invocation_expr(S, &args[i], callee->params[i].type) != 0) {
                return -1;
            }
        }
        for (int i = fixed; i < arg_count; i++) {
            if (!is_poly_expr(args[i]) &&
                adapt_invocation_expr(S, &args[i], elem) != 0) {
                return -1;
            }
        }
        return 0;
    }
    if (callee->is_varargs && callee->param_count >= 1 &&
        arg_count >= callee->param_count - 1) {
        fail_at(S, line, col, "argument type mismatch");
        return -1;
    }
    if (callee->param_count != arg_count) {
        fail_at(S, line, col, "wrong number of arguments");
        return -1;
    }
    fail_at(S, line, col, "argument type mismatch");
    return -1;
}

static int check_call_args(Sema *S, AstExpr *call, const AstMethod *callee) {
    return check_args_against(S, call->u.call.args, call->u.call.arg_count,
                              callee, call->line, call->col);
}

/* 沿本地 super 链找到跨到 classpath/Bootstrap 的第一个外部父类。
   ClassInfo.super 在外部父类边界上没有本地下标。 */
static const char *local_external_super_name(Sema *S, const char *cls_name) {
    int ci = class_index(S, cls_name);
    int guard = 0;
    for (int c = ci; c >= 0 && guard++ <= S->class_count;
         c = S->classes[c].super) {
        const ClassInfo *info = &S->classes[c];
        if (info->super >= 0) continue;
        const AstClass *decl = info->decl;
        const char *super_name = decl ? decl->super_name : NULL;
        if (super_name && super_name[0] && class_index(S, super_name) < 0)
            return super_name;
        /* 未显式写 extends 的类/接口，继承链根是 java.lang.Object。 */
        if (!super_name || !super_name[0]) return "java/lang/Object";
        return NULL;
    }
    return NULL;
}

static int binary_name_list_contains(char **names, int count, const char *name) {
    for (int i = 0; i < count; i++) {
        if (names[i] && strcmp(names[i], name) == 0) return 1;
    }
    return 0;
}

/* 收集本地类继承链上直接 implements 的外部接口；外部父类自身的接口由
   external_lookup_walk 沿外部 super 链自行展开。 */
static int local_collect_external_ifaces(Sema *S, const char *cls_name,
                                         char ***out, int *count) {
    *out = NULL;
    *count = 0;
    int cap = 0;
    int ci = class_index(S, cls_name);
    int guard = 0;

    for (int c = ci; c >= 0 && guard++ <= S->class_count;
         c = S->classes[c].super) {
        const AstClass *k = S->classes[c].decl;
        if (!k) break;
        for (int j = 0; j < k->iface_count; j++) {
            const char *iname = k->ifaces[j];
            if (!iname || class_index(S, iname) >= 0) continue;
            if (binary_name_list_contains(*out, *count, iname)) continue;

            if (*count >= cap) {
                int ncap = cap ? cap * 2 : 4;
                char **next = realloc(*out, (size_t)ncap * sizeof(*next));
                if (!next) {
                    for (int i = 0; i < *count; i++) free((*out)[i]);
                    free(*out);
                    *out = NULL;
                    *count = 0;
                    return -1;
                }
                *out = next;
                cap = ncap;
            }
            (*out)[*count] = dup_text(iname);
            if (!(*out)[*count]) {
                for (int i = 0; i < *count; i++) free((*out)[i]);
                free(*out);
                *out = NULL;
                *count = 0;
                return -1;
            }
            (*count)++;
        }
    }
    return 0;
}

/* 本地 AST 方法查找失败后，从外部父类链或外部接口默认方法解析继承调用。
   返回 1：命中并已回填 call；0：没有适用方法；-1：已产生语义诊断。 */
static int apply_external_inherited_call(Sema *S, AstExpr *e,
                                         const char *lookup_owner,
                                         const char *ref_owner,
                                         int invoke_special,
                                         int from_interface) {
    ExternalMethodHit hit;
    if (resolve_external_instance_method(S, lookup_owner, e->u.call.name,
                                         e->u.call.args, e->u.call.arg_count,
                                         &hit) != 0)
        return 0;

    /* 接口 static 方法不被实现类继承，不能通过简单方法名/this 调用。 */
    if (from_interface && hit.is_static) {
        external_method_hit_free(&hit);
        return 0;
    }

    int implicit_this = (e->u.call.receiver == NULL);
    if (hit.is_static && !implicit_this) {
        external_method_hit_free(&hit);
        fail_at(S, e->line, e->col, "static method called on instance");
        return -1;
    }
    if (!hit.is_static) {
        /* 显式接收者（如 obj.m()）不依赖当前实例上下文；只有隐式 this 调用
           才要求当前方法本身是实例方法。 */
        if (implicit_this && (!S->method || S->method->is_static)) {
            external_method_hit_free(&hit);
            fail_at(S, e->line, e->col, "instance method call from static context");
            return -1;
        }
        if (implicit_this) {
            e->u.call.receiver = synthetic_this_expr(S, e->line, e->col);
            if (!e->u.call.receiver) {
                external_method_hit_free(&hit);
                fail_at(S, e->line, e->col, "out of memory");
                return -1;
            }
        }
    }

    char what[192];
    snprintf(what, sizeof(what), "%s()", e->u.call.name);
    if (access_check(S, hit.access, hit.decl_owner, what, e->line, e->col) != 0) {
        external_method_hit_free(&hit);
        return -1;
    }

    AstMethod tmp;
    if (external_desc_to_ast_method(S, hit.desc, hit.flags, &tmp) != 0) {
        external_method_hit_free(&hit);
        fail_at(S, e->line, e->col, "unknown method call");
        return -1;
    }
    const char *recv_sig = (e->u.call.receiver && e->u.call.receiver->ty.sig)
                               ? e->u.call.receiver->ty.sig
                               : NULL;
    ext_generic_apply_method(S, &hit, lookup_owner, recv_sig,
                             e->u.call.args, e->u.call.arg_count, &tmp);
    if (check_call_args(S, e, &tmp) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    if (check_checked_exception_names(S, hit.throws_names, hit.throws_count,
                                      e->line, e->col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    ext_generic_infer_poly_returns(S, &hit, lookup_owner, recv_sig,
                                   e->u.call.args, e->u.call.arg_count, &tmp);
    call_set_varargs_pack(S, e, &tmp);
    e->ty = tmp.return_type;
    free(tmp.params);

    const char *owner = invoke_special ? hit.decl_owner
                                       : (ref_owner ? ref_owner : hit.decl_owner);
    char *owner_copy = dup_text(owner);
    char *desc = hit.desc;
    hit.desc = NULL;
    int owner_iface = hit.is_interface_owner;
    int is_static = hit.is_static;
    external_method_hit_free(&hit);

    if (!owner_copy) {
        free(desc);
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    free(e->u.call.decl_owner);
    free(e->u.call.desc);
    e->u.call.decl_owner = owner_copy;
    e->u.call.desc = desc;
    if (is_static) {
        e->u.call.invoke_kind = AST_CALL_STATIC;
        e->u.call.owner_iface = owner_iface;
    } else if (invoke_special) {
        e->u.call.invoke_kind = AST_CALL_SPECIAL;
        e->u.call.owner_iface = 0;
    } else {
        /* 本地子类作为 Methodref 的静态 owner；JVM 解析时会继续进入外部父类。 */
        e->u.call.invoke_kind = AST_CALL_VIRTUAL;
        e->u.call.owner_iface = 0;
    }
    return 1;
}

/* 类父链优先于接口默认方法；super.m() 只查直接外部父类。 */
static int apply_external_inherited_lookup(Sema *S, AstExpr *e,
                                            const char *cls_name,
                                            const char *ref_owner,
                                            int invoke_special) {
    const char *ext_super = local_external_super_name(S, cls_name);
    if (ext_super) {
        int rc = apply_external_inherited_call(S, e, ext_super, ref_owner,
                                               invoke_special, 0);
        if (rc != 0) return rc;
    }
    if (invoke_special) return 0;

    char **ifaces = NULL;
    int iface_count = 0;
    if (local_collect_external_ifaces(S, cls_name, &ifaces, &iface_count) != 0) {
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }

    int rc = 0;
    for (int i = 0; i < iface_count; i++) {
        rc = apply_external_inherited_call(S, e, ifaces[i], ref_owner, 0, 1);
        if (rc != 0) break;
    }
    for (int i = 0; i < iface_count; i++) free(ifaces[i]);
    free(ifaces);
    return rc;
}

/* I.super.m(...)：显式调用直接父接口 I 的（默认）方法。
   JLS 15.12.1 要求 I 是当前类的直接超接口，并且只能出现在实例上下文里；
   语义上是**非虚**调用——这正是 JVM 把 invokespecial 也留给接口方法的原因
   （JVMS 6.5：InterfaceMethodref 形式的 invokespecial）。 */
static AstTypeRef resolve_iface_super_call(Sema *S, AstExpr *e) {
    AstExpr *recv = e->u.call.receiver;
    const char *raw_name = recv->u.iface_super;
    char *iname = NULL;
    int ci = S->cls ? class_index(S, S->cls->name) : -1;
    int direct = 0;

    if (resolve_binary_type_name(S, raw_name, recv->line, recv->col, &iname) != 0) {
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (ci >= 0) {
        const AstClass *decl = S->classes[ci].decl;
        for (int k = 0; k < decl->iface_count; k++) {
            const char *cur = decl->ifaces[k];
            if (cur && (strcmp(cur, iname) == 0 ||
                        (raw_name && strcmp(cur, raw_name) == 0))) {
                direct = 1;
                break;
            }
        }
    }
    if (!direct || !S->method || S->method->is_static) {
        char msg[192];
        snprintf(msg, sizeof(msg), "not an enclosing class: %s", raw_name);
        fail_at(S, recv->line, recv->col, msg);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }

    int ii = class_index(S, iname);
    if (ii >= 0) {
        if (!class_is_interface(S, ii)) {
            char msg[192];
            snprintf(msg, sizeof(msg), "not an enclosing class: %s", raw_name);
            fail_at(S, recv->line, recv->col, msg);
            free(iname);
            return ast_ty_builtin(AST_TY_VOID);
        }

        MethodRef mr;
        if (!iface_method_lookup(S, ii, e->u.call.name, e->u.call.args,
                                 e->u.call.arg_count, &mr)) {
            fail_at(S, e->line, e->col, "unknown method call");
            free(iname);
            return ast_ty_builtin(AST_TY_VOID);
        }
        /* 抽象方法不能这样访问：I.super 只能用来「借用」默认实现 */
        if (mr.method->is_abstract) {
            char sig[160];
            char msg[256];
            method_sig_text(mr.method, sig, sizeof(sig));
            snprintf(msg, sizeof(msg),
                     "abstract method %s in %s cannot be accessed directly", sig,
                     mr.owner->name);
            fail_at(S, e->line, e->col, msg);
            free(iname);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (mr.method->is_static) {
            fail_at(S, e->line, e->col, "unknown method call");
            free(iname);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (check_call_args(S, e, mr.method) != 0) {
            free(iname);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (check_ast_method_throws(S, mr.method, e->line, e->col) != 0) {
            free(iname);
            return ast_ty_builtin(AST_TY_VOID);
        }
        call_set_varargs_pack(S, e, mr.method);
        /* JVMS 4.4.2：限定类型就是写在源码里的 I，而不是真正声明该方法的接口 */
        e->u.call.decl_owner = iname;
        e->u.call.desc = build_ast_descriptor(S, mr.method);
        if (!e->u.call.desc) {
            fail_at(S, e->line, e->col, "out of memory");
            return ast_ty_builtin(AST_TY_VOID);
        }
        e->u.call.invoke_kind = AST_CALL_SPECIAL;
        e->u.call.owner_iface = 1;
        e->ty = mr.method->return_type;
        return e->ty;
    }

    if (!cp_has_class(S->classpath, iname)) {
        char msg[192];
        snprintf(msg, sizeof(msg), "not an enclosing class: %s", raw_name);
        fail_at(S, recv->line, recv->col, msg);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }

    ExternalMethodHit hit;
    if (resolve_external_instance_method(S, iname, e->u.call.name,
                                         e->u.call.args, e->u.call.arg_count,
                                         &hit) != 0) {
        fail_at(S, e->line, e->col, "unknown method call");
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (hit.flags & ACC_ABSTRACT) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "abstract method %s in %s cannot be accessed directly",
                 e->u.call.name, hit.decl_owner ? hit.decl_owner : iname);
        fail_at(S, e->line, e->col, msg);
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (hit.is_static) {
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "static interface method %s() cannot be accessed via %s.super",
                 e->u.call.name, raw_name);
        fail_at(S, e->line, e->col, msg);
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    char what[192];
    snprintf(what, sizeof(what), "%s()", e->u.call.name);
    if (access_check(S, hit.access, hit.decl_owner, what, e->line, e->col) != 0) {
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }

    AstMethod tmp;
    if (external_desc_to_ast_method(S, hit.desc, hit.flags, &tmp) != 0) {
        fail_at(S, e->line, e->col, "unknown method call");
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    ext_generic_apply_method(S, &hit, iname, NULL,
                             e->u.call.args, e->u.call.arg_count, &tmp);
    if (check_call_args(S, e, &tmp) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (check_checked_exception_names(S, hit.throws_names, hit.throws_count,
                                      e->line, e->col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    ext_generic_infer_poly_returns(S, &hit, iname, NULL,
                                   e->u.call.args, e->u.call.arg_count, &tmp);
    call_set_varargs_pack(S, e, &tmp);
    e->ty = tmp.return_type;
    free(tmp.params);

    e->u.call.decl_owner = iname;
    e->u.call.desc = hit.desc;
    hit.desc = NULL;
    external_method_hit_free(&hit);
    /* 外部父接口默认方法同样生成 InterfaceMethodref 形式的 invokespecial。 */
    e->u.call.invoke_kind = AST_CALL_SPECIAL;
    e->u.call.owner_iface = 1;
    return e->ty;
}

static int typecheck_stmt(Sema *S, AstStmt *s);
static int typecheck_block(Sema *S, AstBlock *b, int push_scope);
static int block_always_returns(const AstBlock *b);
static AstTypeRef type_of(Sema *S, AstExpr *e);
static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

/* 同一个签名（名字 + 参数表）在接口图里只算一个抽象方法 */
static int sam_sig_same(const AstMethod *a, const AstMethod *b) {
    if (!a || !b || !a->name || !b->name) return 0;
    if (strcmp(a->name, b->name) != 0) return 0;
    if (a->param_count != b->param_count) return 0;
    for (int i = 0; i < a->param_count; i++) {
        if (a->params[i].type.kind != b->params[i].type.kind) return 0;
        if (a->params[i].type.kind == AST_TY_OBJECT) {
            const char *ac = a->params[i].type.cls;
            const char *bc = b->params[i].type.cls;
            if (!ac || !bc || strcmp(ac, bc) != 0) return 0;
        }
    }
    return 1;
}

/* Object 的 public 方法不算函数式接口的抽象方法（JLS 9.8） */
static int sam_is_object_method(const AstMethod *m) {
    if (!m || !m->name) return 0;
    if (strcmp(m->name, "toString") == 0 && m->param_count == 0) return 1;
    if (strcmp(m->name, "hashCode") == 0 && m->param_count == 0) return 1;
    if (strcmp(m->name, "equals") == 0 && m->param_count == 1) return 1;
    return 0;
}

static int sam_collect(Sema *S, int ci, const AstMethod **out, int *count,
                       int cap, int depth) {
    if (ci < 0 || ci >= S->class_count || depth > 32) return 0;
    const ClassInfo *info = &S->classes[ci];
    const AstClass *cl = info->decl;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (m->is_static || !m->is_abstract) continue;
        if (sam_is_object_method(m)) continue;
        int dup = 0;
        for (int k = 0; k < *count; k++) {
            if (sam_sig_same(out[k], m)) { dup = 1; break; }
        }
        if (!dup) {
            if (*count >= cap) return -1;
            out[(*count)++] = m;
        }
    }
    for (int k = 0; k < info->iface_count; k++) {
        if (sam_collect(S, info->ifaces[k], out, count, cap, depth + 1) != 0) {
            return -1;
        }
    }
    if (info->super >= 0) {
        return sam_collect(S, info->super, out, count, cap, depth + 1);
    }
    return 0;
}

/* 找到目标函数式接口的唯一抽象方法；失败时已报错。 */
static const AstMethod *sam_find(Sema *S, AstTypeRef iface, AstExpr *at) {
    if (iface.kind != AST_TY_OBJECT || !iface.cls) {
        fail_at(S, at->line, at->col, "lambda target type must be an interface");
        return NULL;
    }
    int ci = class_index(S, iface.cls);
    if (ci < 0) {
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "functional interface '%s' must be declared in this source file",
                 iface.cls);
        fail_at(S, at->line, at->col, msg);
        return NULL;
    }
    if (!class_is_interface(S, ci)) {
        fail_at(S, at->line, at->col, "target type is not a functional interface");
        return NULL;
    }
    const AstMethod *cands[64];
    int n = 0;
    if (sam_collect(S, ci, cands, &n, 64, 0) != 0) {
        fail_at(S, at->line, at->col, "functional interface is too complex");
        return NULL;
    }
    if (n != 1) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "not a functional interface: %d abstract methods", n);
        fail_at(S, at->line, at->col, msg);
        return NULL;
    }
    return cands[0];
}

/* 外部泛型函数式接口的 SAM 解析结果。params 由 external_desc_to_ast_method
   分配；hit 持有 Signature / 声明类等字符串。 */
typedef struct {
    ExternalMethodHit hit;
    AstMethod method;
    int loaded;
} ExtSam;

static void ext_sam_free(ExtSam *sam) {
    if (!sam || !sam->loaded) return;
    free(sam->method.name);
    free(sam->method.params);
    external_method_hit_free(&sam->hit);
    memset(sam, 0, sizeof(*sam));
}

static int ext_sam_is_object_desc(const char *name, const char *desc) {
    if (!name || !desc) return 0;
    if (strcmp(name, "toString") == 0 && strcmp(desc, "()Ljava/lang/String;") == 0)
        return 1;
    if (strcmp(name, "hashCode") == 0 && strcmp(desc, "()I") == 0)
        return 1;
    if (strcmp(name, "equals") == 0 &&
        strcmp(desc, "(Ljava/lang/Object;)Z") == 0)
        return 1;
    return 0;
}

/* 从 classpath 接口读取唯一抽象方法，并按 expected 的泛型实参/捕获变化细化。
   字节码描述符始终保留外部类文件中的擦除形式。 */
static int ext_sam_load(Sema *S, AstTypeRef expected, AstExpr *at,
                        ExtSam *out) {
    memset(out, 0, sizeof(*out));
    if (expected.kind != AST_TY_OBJECT || !expected.cls) {
        fail_at(S, at->line, at->col, "lambda target type must be an interface");
        return -1;
    }

    ExtIfaceReq *reqs = NULL;
    int count = 0, cap = 0;
    if (ext_iface_collect_abstract(S, expected.cls, 0, expected.cls,
                                   &reqs, &count, &cap) != 0) {
        fail_at(S, at->line, at->col, "functional interface is too complex");
        goto fail;
    }

    int chosen = -1;
    int abstract_count = 0;
    for (int i = 0; i < count; i++) {
        if (ext_sam_is_object_desc(reqs[i].name, reqs[i].desc)) continue;
        abstract_count++;
        chosen = i;
    }
    if (abstract_count != 1 || chosen < 0) {
        fail_at(S, at->line, at->col, "target type is not a functional interface");
        goto fail;
    }

    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, reqs[chosen].owner, &cf, &bytes) != 0) {
        fail_at(S, at->line, at->col, "functional interface class is unavailable");
        goto fail;
    }

    const MethodInfo *mi = NULL;
    for (uint16_t i = 0; i < cf.methods_count; i++) {
        const MethodInfo *candidate = &cf.methods[i];
        const char *mn = cf_utf8(&cf, candidate->name_index);
        const char *ds = cf_utf8(&cf, candidate->desc_index);
        if (mn && ds && strcmp(mn, reqs[chosen].name) == 0 &&
            strcmp(ds, reqs[chosen].desc) == 0) {
            mi = candidate;
            break;
        }
    }
    if (!mi) {
        cf_free(&cf);
        free(bytes);
        fail_at(S, at->line, at->col, "functional interface method is unavailable");
        goto fail;
    }

    const char *sig = mi->signature_index
                          ? cf_utf8(&cf, mi->signature_index)
                          : NULL;
    out->hit.desc = dup_text(reqs[chosen].desc);
    out->hit.signature = sig ? dup_text(sig) : NULL;
    out->hit.decl_owner = dup_text(reqs[chosen].owner);
    out->hit.flags = mi->access_flags;
    out->hit.access = ast_access_from_flags(mi->access_flags);
    out->hit.is_static = (mi->access_flags & ACC_STATIC) != 0;
    out->hit.is_varargs = (mi->access_flags & ACC_VARARGS) != 0;
    out->hit.is_interface_owner = 1;
    if (!out->hit.desc ||
        (sig && !out->hit.signature) || !out->hit.decl_owner ||
        external_desc_to_ast_method(S, reqs[chosen].desc, mi->access_flags,
                                    &out->method) != 0) {
        cf_free(&cf);
        free(bytes);
        fail_at(S, at->line, at->col, "out of memory");
        goto fail;
    }
    out->method.name = dup_text(reqs[chosen].name);
    out->method.erased_desc = sema_intern(S, reqs[chosen].desc);
    if (!out->method.name || !out->method.erased_desc) {
        cf_free(&cf);
        free(bytes);
        fail_at(S, at->line, at->col, "out of memory");
        goto fail;
    }
    out->loaded = 1;
    cf_free(&cf);
    free(bytes);

    ext_generic_apply_method(S, &out->hit, expected.cls, expected.sig,
                             NULL, 0, &out->method);

    /* Consumer<? super CAP> 或外层 Box<? super ...>.consume(Consumer<T>)
       中的捕获形参，在 lambda 体内只能按上界 Object 使用；方法引用也必须
       接受 Object 形参的实现。extends 捕获保留已替换出的上界类型。 */
    if (out->hit.signature && out->method.param_count > 0) {
        ExtTypeMap map;
        ext_generic_decl_map_with_sig(S, expected.cls, expected.sig,
                                      out->hit.decl_owner, &map);
        const char *p = generic_sig_skip_formals(out->hit.signature);
        if (*p == '(') p++;
        for (int i = 0; i < out->method.param_count && p && *p != ')'; i++) {
            const char *seg = p;
            p = generic_sig_skip_type(p);
            if (!p || p <= seg) break;

            char var[64];
            if (!generic_sig_var_name(seg, var, sizeof(var))) continue;
            const ExtTypeVar *v = ext_map_find(&map, var);
            char variance = 0;
            if (v && (v->wildcard == '+' || v->wildcard == '-' ||
                      v->wildcard == '*')) {
                variance = v->wildcard;
            } else if (expected.capture_variance &&
                       expected.capture_arg_index >= 0 && v) {
                int formal = (int)(v - map.items);
                if (formal == expected.capture_arg_index)
                    variance = expected.capture_variance;
            }
            if (!variance || i >= out->method.param_count) continue;

            out->method.params[i].type.capture_variance = variance;
            if (variance == '-' || variance == '*') {
                AstTypeRef upper =
                    ast_ty_object(sema_intern(S, "java/lang/Object"));
                upper.capture_variance = variance;
                out->method.params[i].type = upper;
            }
        }
    }

    for (int i = 0; i < count; i++)
        ext_iface_req_free(&reqs[i]);
    free(reqs);
    return 0;

fail:
    for (int i = 0; i < count; i++)
        ext_iface_req_free(&reqs[i]);
    free(reqs);
    ext_sam_free(out);
    return -1;
}

static char *sam_descriptor_dup(Sema *S, const AstMethod *sam) {
    if (sam && sam->erased_desc) return dup_text(sam->erased_desc);
    return build_ast_descriptor(S, sam);
}

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

static AstTypeRef type_lambda(Sema *S, AstExpr *e, AstTypeRef expected) {
    ExtSam ext_sam;
    memset(&ext_sam, 0, sizeof(ext_sam));
    const AstMethod *sam = NULL;
    int expected_ci = class_index(S, expected.cls);
    if (expected_ci >= 0) {
        sam = sam_find(S, expected, e);
    } else if (ext_sam_load(S, expected, e, &ext_sam) == 0) {
        sam = &ext_sam.method;
    }
    if (!sam) {
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (e->u.lambda.param_count != sam->param_count) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "lambda has %d parameters, functional interface method needs %d",
                 e->u.lambda.param_count, sam->param_count);
        fail_at(S, e->line, e->col, msg);
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }
    for (int i = 0; i < e->u.lambda.param_count; i++) {
        AstTypeRef want = sam->params[i].type;
        AstTypeRef got = e->u.lambda.param_types[i];
        if (got.kind != AST_TY_VOID) {
            if (want.capture_variance) {
                fail_at(S, e->line, e->col,
                        "explicit lambda parameter type does not match captured type");
                ext_sam_free(&ext_sam);
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (!ty_same(want, got)) {
                fail_at(S, e->line, e->col, "lambda parameter type mismatch");
                ext_sam_free(&ext_sam);
                return ast_ty_builtin(AST_TY_VOID);
            }
        }
        e->u.lambda.param_types[i] = want;
    }

    /* 捕获类型按 lambda 外层的局部变量确定；this 是外围实例 */
    for (int i = 0; i < e->u.lambda.cap_count; i++) {
        if (strcmp(e->u.lambda.cap_names[i], "this") == 0) {
            e->u.lambda.cap_types[i] = ast_ty_object(S->cls ? S->cls->name : NULL);
        } else {
            int idx = locals_find(&S->locals, e->u.lambda.cap_names[i]);
            if (idx < 0) {
                char msg[160];
                snprintf(msg, sizeof(msg), "cannot capture variable '%s'",
                         e->u.lambda.cap_names[i]);
                fail_at(S, e->line, e->col, msg);
                ext_sam_free(&ext_sam);
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->u.lambda.cap_types[i] = S->locals.types[idx];
        }
    }

    e->u.lambda.iface = expected;
    e->u.lambda.impl_owner_iface = (S->cls && S->cls->is_interface) ? 1 : 0;
    free(e->u.lambda.sam_name);
    free(e->u.lambda.sam_desc);
    free(e->u.lambda.inst_desc);
    e->u.lambda.sam_name = dup_text(sam->name);
    e->u.lambda.sam_desc = sam_descriptor_dup(S, sam);
    e->u.lambda.inst_desc = build_ast_descriptor(S, sam);
    e->u.lambda.ret_type = sam->return_type;
    if (!e->u.lambda.sam_name || !e->u.lambda.sam_desc ||
        !e->u.lambda.inst_desc) {
        fail_at(S, e->line, e->col, "out of memory");
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    if (scope_push(S, S->locals.count) != 0) {
        fail_at(S, e->line, e->col, "out of memory");
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }
    for (int i = 0; i < sam->param_count; i++) {
        if (locals_add(S, e->u.lambda.param_names[i], sam->params[i].type,
                       e->line, e->col) < 0) {
            scope_pop(S);
            ext_sam_free(&ext_sam);
            return ast_ty_builtin(AST_TY_VOID);
        }
    }
    AstTypeRef saved_ret = S->ret_override;
    int saved_has = S->has_ret_override;
    AstTypeRef saved_join = S->lambda_join_ret;
    int saved_lambda_has = S->lambda_has_return;
    int saved_collect = S->lambda_return_collect;
    S->ret_override = sam->return_type;
    S->has_ret_override = 1;
    S->lambda_join_ret = ast_ty_builtin(AST_TY_VOID);
    S->lambda_has_return = 0;
    S->lambda_return_collect = 1;
    AstBlock body;
    body.items = e->u.lambda.body_items;
    body.count = e->u.lambda.body_count;
    int rc = typecheck_block(S, &body, 0);
    if (rc == 0 && sam->return_type.kind != AST_TY_VOID &&
        !block_always_returns(&body)) {
        fail_at(S, e->line, e->col, "lambda body must return a value");
        rc = -1;
    }
    AstTypeRef inferred_ret = S->lambda_join_ret;
    int inferred_has = S->lambda_has_return;
    S->ret_override = saved_ret;
    S->has_ret_override = saved_has;
    S->lambda_join_ret = saved_join;
    S->lambda_has_return = saved_lambda_has;
    S->lambda_return_collect = saved_collect;
    scope_pop(S);
    if (rc != 0) {
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    /* lambda 实现方法保留捕获上界描述符；LambdaMetafactory 会以擦除 SAM
       作为接口方法类型，并在运行时生成到特化实例类型的桥接适配。 */
    ext_sam_free(&ext_sam);

    e->u.lambda.inferred_ret = inferred_ret;
    e->u.lambda.has_inferred_ret = inferred_has &&
                                   inferred_ret.kind != AST_TY_VOID;
    e->ty = expected;
    return e->ty;
}

/* 在类/接口的继承图里按名字找方法，并对签名做 SAM 兼容检查。 */
static const AstMethod *find_method_ref(Sema *S, const char *owner, const char *name,
                                        int want_static, const AstMethod *sam,
                                        int bound, const AstMethod **owner_out,
                                        const AstClass **decl_out) {
    int ci = class_index(S, owner);
    if (ci < 0) return NULL;
    /* 广度优先地沿父类与接口走；逐个同名方法试签名 */
    int stack[64];
    int sp = 0;
    stack[sp++] = ci;
    int seen[64];
    int sn = 0;
    while (sp > 0) {
        int cur = stack[--sp];
        int dup = 0;
        for (int i = 0; i < sn; i++) if (seen[i] == cur) dup = 1;
        if (dup) continue;
        if (sn < 64) seen[sn++] = cur;
        const AstClass *cl = S->classes[cur].decl;
        for (int i = 0; i < cl->method_count; i++) {
            const AstMethod *m = &cl->methods[i];
            if (m->is_ctor || !m->name || strcmp(m->name, name) != 0) continue;
            if (m->is_static != want_static) continue;
            int ok = 1;
            if (want_static) {
                if (m->param_count != sam->param_count) ok = 0;
                for (int k = 0; ok && k < m->param_count; k++) {
                    if (!ty_assignable(S, m->params[k].type, sam->params[k].type))
                        ok = 0;
                }
            } else {
                int off = bound ? 0 : 1;
                if (m->param_count + off != sam->param_count) ok = 0;
                for (int k = 0; ok && k < m->param_count; k++) {
                    if (!ty_assignable(S, m->params[k].type,
                                       sam->params[k + off].type)) ok = 0;
                }
            }
            if (ok) {
                if (owner_out) *owner_out = m;
                if (decl_out) *decl_out = cl;
                return m;
            }
        }
        const ClassInfo *info = &S->classes[cur];
        if (info->super >= 0 && sp < 64) stack[sp++] = info->super;
        for (int k = 0; k < info->iface_count && sp < 64; k++) {
            stack[sp++] = info->ifaces[k];
        }
    }
    return NULL;
}

typedef struct {
    char *owner;
    char *name;
    char *desc;
    uint16_t flags;
    int owner_is_interface;
    AstMethod method;
} ExtMethodRefHit;

static void ext_method_ref_hit_free(ExtMethodRefHit *hit) {
    if (!hit) return;
    free(hit->owner);
    free(hit->name);
    free(hit->desc);
    free(hit->method.params);
    memset(hit, 0, sizeof(*hit));
}

static int ext_method_ref_match(Sema *S, const char *owner, const char *name,
                                const char *desc, uint16_t flags,
                                int owner_is_interface,
                                const AstMethod *sam,
                                int bound, int want_static,
                                ExtMethodRefHit *hit) {
    if ((flags & ACC_STATIC) != (want_static ? ACC_STATIC : 0)) return 0;
    if (flags & ACC_BRIDGE) return 0;

    AstMethod m;
    memset(&m, 0, sizeof(m));
    if (external_desc_to_ast_method(S, desc, flags, &m) != 0) return 0;
    m.name = dup_text(name);
    if (!m.name) {
        free(m.params);
        return -1;
    }

    int ok = 1;
    if (want_static) {
        if (m.param_count != sam->param_count) ok = 0;
        for (int k = 0; ok && k < m.param_count; k++) {
            if (!ty_assignable(S, m.params[k].type, sam->params[k].type))
                ok = 0;
        }
    } else {
        int off = bound ? 0 : 1;
        if (m.param_count + off != sam->param_count) ok = 0;
        for (int k = 0; ok && k < m.param_count; k++) {
            if (!ty_assignable(S, m.params[k].type,
                               sam->params[k + off].type))
                ok = 0;
        }
    }

    if (!ok) {
        free(m.name);
        free(m.params);
        return 0;
    }

    memset(hit, 0, sizeof(*hit));
    hit->owner = dup_text(owner);
    hit->name = m.name; /* 转移 */
    hit->desc = dup_text(desc);
    hit->flags = flags;
    hit->owner_is_interface = owner_is_interface;
    hit->method = m;
    if (!hit->owner || !hit->desc) {
        ext_method_ref_hit_free(hit);
        return -1;
    }
    return 1;
}

/* 沿外部 class 的父类与接口查找方法引用目标。class 方法优先于接口默认方法，
   与 JVM 方法解析的类优先模型保持一致。 */
static int ext_find_method_ref_walk(Sema *S, const char *owner,
                                    const char *name, int depth,
                                    int want_static, const AstMethod *sam,
                                    int bound, ExtMethodRefHit *hit) {
    if (depth > 32 || !owner)
        return 0;

    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, owner, &cf, &bytes) != 0) return 0;

    int owner_iface = (cf.access_flags & ACC_INTERFACE) != 0;
    int found = 0;
    for (uint16_t i = 0; i < cf.methods_count && !found; i++) {
        const MethodInfo *mi = &cf.methods[i];
        const char *mn = cf_utf8(&cf, mi->name_index);
        const char *ds = cf_utf8(&cf, mi->desc_index);
        if (!mn || !ds || mn[0] == '<' || strcmp(mn, name) != 0) continue;
        int rc = ext_method_ref_match(S, owner, mn, ds, mi->access_flags,
                                      owner_iface, sam, bound, want_static, hit);
        if (rc < 0) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        if (rc > 0) found = 1;
    }

    char super_name[256] = {0};
    const char *sn = cf_cp_class_name_at(&cf, cf.super_class);
    if (sn) {
        strncpy(super_name, sn, sizeof(super_name) - 1);
        super_name[sizeof(super_name) - 1] = 0;
    }

    int in = (int)cf.interfaces_count;
    char (*ifaces)[256] = NULL;
    if (!found && in > 0) {
        ifaces = calloc((size_t)in, sizeof(*ifaces));
        if (!ifaces) {
            cf_free(&cf);
            free(bytes);
            return -1;
        }
        for (int i = 0; i < in; i++) {
            const char *p = cf_cp_class_name_at(&cf, cf.interfaces[i]);
            if (p) {
                strncpy(ifaces[i], p, sizeof(ifaces[i]) - 1);
                ifaces[i][sizeof(ifaces[i]) - 1] = 0;
            }
        }
    }

    cf_free(&cf);
    free(bytes);

    if (!found && super_name[0]) {
        int rc = ext_find_method_ref_walk(S, super_name, name, depth + 1,
                                          want_static, sam, bound, hit);
        if (rc != 0) {
            free(ifaces);
            return rc;
        }
    }
    for (int i = 0; !found && i < in; i++) {
        if (!ifaces[i][0]) continue;
        int rc = ext_find_method_ref_walk(S, ifaces[i], name, depth + 1,
                                          want_static, sam, bound, hit);
        if (rc < 0) {
            free(ifaces);
            return -1;
        }
        if (rc > 0) found = 1;
    }
    free(ifaces);
    return found;
}

static AstTypeRef type_external_ctor_ref(Sema *S, AstExpr *e,
                                         const AstMethod *sam,
                                         AstTypeRef expected,
                                         char *owner_bin) {
    ClassFile cf;
    uint8_t *bytes = NULL;
    if (ext_read_class(S, owner_bin, &cf, &bytes) != 0) {
        fail_at(S, e->line, e->col, "no suitable constructor for method reference");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    if (cf.access_flags & (ACC_INTERFACE | ACC_ABSTRACT)) {
        char msg[224];
        snprintf(msg, sizeof(msg), "%s is abstract; cannot be instantiated",
                 owner_bin);
        fail_at(S, e->line, e->col, msg);
        cf_free(&cf);
        free(bytes);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    ExtMethodRefHit hit;
    memset(&hit, 0, sizeof(hit));
    int found = 0;
    for (uint16_t i = 0; i < cf.methods_count && !found; i++) {
        const MethodInfo *mi = &cf.methods[i];
        const char *mn = cf_utf8(&cf, mi->name_index);
        const char *ds = cf_utf8(&cf, mi->desc_index);
        if (!mn || !ds || strcmp(mn, "<init>") != 0) continue;
        int rc = ext_method_ref_match(S, owner_bin, mn, ds, mi->access_flags,
                                      0, sam, 1, 0, &hit);
        if (rc < 0) {
            cf_free(&cf);
            free(bytes);
            free(owner_bin);
            fail_at(S, e->line, e->col, "out of memory");
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (rc > 0) found = 1;
    }
    cf_free(&cf);
    free(bytes);

    if (!found) {
        fail_at(S, e->line, e->col,
                "no matching constructor for method reference");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    if (access_check(S, ast_access_from_flags(hit.flags), hit.owner,
                     "<init>()", e->line, e->col) != 0) {
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    if (!ty_assignable(S, sam->return_type, ast_ty_object(owner_bin))) {
        fail_at(S, e->line, e->col,
                "constructor reference return type does not match functional interface");
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char *sam_desc = sam_descriptor_dup(S, sam);
    char *inst_desc = build_ast_descriptor(S, sam);
    char *sam_name = dup_text(sam->name);
    char *impl_name = dup_text("<init>");
    if (!sam_desc || !inst_desc || !sam_name || !impl_name) {
        fail_at(S, e->line, e->col, "out of memory");
        free(sam_desc);
        free(inst_desc);
        free(sam_name);
        free(impl_name);
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    free(owner_bin);
    e->u.method_ref.iface = expected;
    e->u.method_ref.impl_owner_iface = 0;
    e->u.method_ref.sam_name = sam_name;
    e->u.method_ref.sam_desc = sam_desc;
    e->u.method_ref.inst_desc = inst_desc;
    e->u.method_ref.sam_ret = sam->return_type;
    e->u.method_ref.impl_ret = ast_ty_object(hit.owner);
    e->u.method_ref.impl_owner = hit.owner;
    e->u.method_ref.impl_name = impl_name;
    e->u.method_ref.impl_desc = hit.desc;
    e->u.method_ref.ref_kind = 8; /* REF_newInvokeSpecial */
    e->ty = expected;

    /* owner/desc/name 已转移给 AST；参数列表仍由 hit 的清理函数释放。 */
    hit.owner = NULL;
    hit.desc = NULL;
    hit.name = NULL;
    ext_method_ref_hit_free(&hit);
    return e->ty;
}

static AstTypeRef type_external_method_ref(Sema *S, AstExpr *e,
                                           const AstMethod *sam,
                                           AstTypeRef expected,
                                           char *owner_bin,
                                           AstTypeRef owner_ty) {
    int bound = !e->u.method_ref.is_type;
    ExtMethodRefHit hit;
    memset(&hit, 0, sizeof(hit));

    int rc = ext_find_method_ref_walk(S, owner_bin, e->u.method_ref.name, 0,
                                     0, sam, bound, &hit);
    if (rc == 0) {
        rc = ext_find_method_ref_walk(S, owner_bin, e->u.method_ref.name, 0,
                                      1, sam, 0, &hit);
    }
    if (rc < 0) {
        fail_at(S, e->line, e->col, "out of memory");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (rc == 0) {
        fail_at(S, e->line, e->col, "no matching method for method reference");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    int is_static = (hit.flags & ACC_STATIC) != 0;
    if (bound && is_static) {
        fail_at(S, e->line, e->col,
                "static method cannot be referenced through an instance");
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char what[192];
    snprintf(what, sizeof(what), "%s()", e->u.method_ref.name);
    if (access_check(S, ast_access_from_flags(hit.flags), hit.owner, what,
                     e->line, e->col) != 0) {
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    int ref_kind;
    if (is_static) {
        ref_kind = 6; /* REF_invokeStatic */
    } else if (hit.owner_is_interface) {
        ref_kind = 9; /* REF_invokeInterface */
    } else if ((hit.flags & ACC_PRIVATE) != 0) {
        ref_kind = 7; /* REF_invokeSpecial */
    } else {
        ref_kind = 5; /* REF_invokeVirtual */
    }

    if (!bound && !is_static) {
        if (sam->param_count < 1 ||
            !ty_assignable(S, owner_ty, sam->params[0].type)) {
            fail_at(S, e->line, e->col,
                    "method reference receiver type does not match functional interface");
            ext_method_ref_hit_free(&hit);
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
    }

    if (!ty_assignable(S, sam->return_type, hit.method.return_type) &&
        !(sam->return_type.kind == AST_TY_VOID &&
          hit.method.return_type.kind == AST_TY_VOID)) {
        fail_at(S, e->line, e->col,
                "method reference return type does not match functional interface");
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char *sam_desc = sam_descriptor_dup(S, sam);
    char *inst_desc = build_ast_descriptor(S, sam);
    char *sam_name = dup_text(sam->name);
    char *impl_name = dup_text(hit.name);
    if (!sam_desc || !inst_desc || !sam_name || !impl_name) {
        fail_at(S, e->line, e->col, "out of memory");
        free(sam_desc);
        free(inst_desc);
        free(sam_name);
        free(impl_name);
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    free(owner_bin);
    e->u.method_ref.iface = expected;
    e->u.method_ref.impl_owner_iface = hit.owner_is_interface ? 1 : 0;
    e->u.method_ref.sam_name = sam_name;
    e->u.method_ref.sam_desc = sam_desc;
    e->u.method_ref.inst_desc = inst_desc;
    e->u.method_ref.sam_ret = sam->return_type;
    e->u.method_ref.impl_ret = hit.method.return_type;
    e->u.method_ref.impl_owner = hit.owner;
    e->u.method_ref.impl_name = impl_name;
    e->u.method_ref.impl_desc = hit.desc;
    e->u.method_ref.ref_kind = ref_kind;
    e->ty = expected;

    /* owner/desc/name 已转移给 AST；参数列表仍由 hit 的清理函数释放。 */
    hit.owner = NULL;
    hit.desc = NULL;
    hit.name = NULL;
    ext_method_ref_hit_free(&hit);
    return e->ty;
}

static AstTypeRef type_method_ref(Sema *S, AstExpr *e, AstTypeRef expected) {
    ExtSam ext_sam;
    memset(&ext_sam, 0, sizeof(ext_sam));
    const AstMethod *sam = NULL;
    if (class_index(S, expected.cls) >= 0) {
        sam = sam_find(S, expected, e);
    } else if (ext_sam_load(S, expected, e, &ext_sam) == 0) {
        sam = &ext_sam.method;
    }
    if (!sam) {
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char *owner_bin = NULL;
    AstTypeRef owner_ty = ast_ty_builtin(AST_TY_VOID);
    if (e->u.method_ref.is_type) {
        if (resolve_binary_type_name(S, e->u.method_ref.type_name, e->line, e->col,
                                     &owner_bin) != 0) {
            return ast_ty_builtin(AST_TY_VOID);
        }
        owner_ty = ast_ty_object(owner_bin);
    } else {
        owner_ty = type_of(S, e->u.method_ref.receiver);
        if (S->failed) {
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (owner_ty.kind != AST_TY_OBJECT || !owner_ty.cls) {
            fail_at(S, e->line, e->col, "method reference receiver must be a reference");
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        owner_bin = dup_text(owner_ty.cls);
        if (!owner_bin) {
            fail_at(S, e->line, e->col, "out of memory");
            return ast_ty_builtin(AST_TY_VOID);
        }
    }

    int ci = class_index(S, owner_bin);
    if (ci < 0) {
        AstTypeRef result;
        if (e->u.method_ref.is_ctor) {
            result = type_external_ctor_ref(S, e, sam, expected, owner_bin);
        } else {
            result = type_external_method_ref(S, e, sam, expected,
                                              owner_bin, owner_ty);
        }
        ext_sam_free(&ext_sam);
        return result;
    }

    const AstMethod *impl = NULL;
    const AstClass *decl = NULL;
    int ref_kind = 0;
    if (e->u.method_ref.is_ctor) {
        const AstClass *cl = S->classes[ci].decl;
        for (int i = 0; i < cl->method_count; i++) {
            const AstMethod *m = &cl->methods[i];
            if (!m->is_ctor || m->param_count != sam->param_count) continue;
            int ok = 1;
            for (int k = 0; ok && k < m->param_count; k++) {
                if (!ty_assignable(S, m->params[k].type, sam->params[k].type)) ok = 0;
            }
            if (ok) { impl = m; decl = cl; break; }
        }
        if (!impl) {
            fail_at(S, e->line, e->col, "no matching constructor for method reference");
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (!ty_assignable(S, sam->return_type, ast_ty_object(owner_bin))) {
            fail_at(S, e->line, e->col,
                    "constructor reference return type does not match functional interface");
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        ref_kind = 8; /* REF_newInvokeSpecial */
    } else {
        int bound = !e->u.method_ref.is_type;
        /* 先试实例方法（绑定接收者或未绑定接收者），再试静态方法 */
        impl = find_method_ref(S, owner_bin, e->u.method_ref.name, 0, sam, bound,
                               NULL, &decl);
        if (impl) {
            ref_kind = (decl && decl->is_interface) ? 9 : 5;
            if (!bound && sam->param_count < 1) {
                impl = NULL;
            }
        }
        if (!impl) {
            impl = find_method_ref(S, owner_bin, e->u.method_ref.name, 1, sam, 0,
                                   NULL, &decl);
            if (impl) ref_kind = 6;
        }
        if (!impl) {
            fail_at(S, e->line, e->col, "no matching method for method reference");
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (!e->u.method_ref.is_type && impl->is_static) {
            fail_at(S, e->line, e->col,
                    "static method cannot be referenced through an instance");
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (!bound && ref_kind != 6) {
            /* 未绑定实例引用：SAM 的第一个参数是接收者 */
            if (sam->param_count < 1 ||
                !ty_assignable(S, sam->params[0].type, owner_ty)) {
                fail_at(S, e->line, e->col,
                        "method reference receiver type does not match functional interface");
                free(owner_bin);
                return ast_ty_builtin(AST_TY_VOID);
            }
        }
        if (impl->access == AST_ACCESS_PRIVATE && !impl->is_static) {
            ref_kind = 7; /* invokespecial */
        }
    }

    if (!e->u.method_ref.is_ctor &&
        !ty_assignable(S, sam->return_type, impl->return_type) &&
        !(sam->return_type.kind == AST_TY_VOID &&
          impl->return_type.kind == AST_TY_VOID)) {
        fail_at(S, e->line, e->col,
                "method reference return type does not match functional interface");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char *desc = build_ast_descriptor(S, impl);
    if (!desc) {
        fail_at(S, e->line, e->col, "out of memory");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }
    char *sam_name = dup_text(sam->name);
    char *sam_desc = sam_descriptor_dup(S, sam);
    char *inst_desc = build_ast_descriptor(S, sam);
    char *impl_name = dup_text(e->u.method_ref.is_ctor ? "<init>"
                                                       : impl->name);
    if (!sam_name || !sam_desc || !inst_desc || !impl_name) {
        fail_at(S, e->line, e->col, "out of memory");
        free(sam_name);
        free(sam_desc);
        free(inst_desc);
        free(impl_name);
        free(desc);
        free(owner_bin);
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    e->u.method_ref.iface = expected;
    e->u.method_ref.impl_owner_iface = (decl && decl->is_interface) ? 1 : 0;
    e->u.method_ref.sam_name = sam_name;
    e->u.method_ref.sam_desc = sam_desc;
    e->u.method_ref.inst_desc = inst_desc;
    e->u.method_ref.sam_ret = sam->return_type;
    e->u.method_ref.impl_ret = impl->return_type;
    e->u.method_ref.impl_owner = owner_bin;
    e->u.method_ref.impl_name = impl_name;
    e->u.method_ref.impl_desc = desc;
    e->u.method_ref.ref_kind = ref_kind;
    if (e->u.method_ref.is_type) {
        /* 类型限定保持不变；绑定接收者已是表达式 */
    }
    ext_sam_free(&ext_sam);
    e->ty = expected;
    return e->ty;
}

/* 引用赋值/返回/字段目标下的三元 poly 推断。
   仅当两个分支都能按赋值上下文适配目标时才改写 AST；否则回退到独立三元类型
   推断，由原有赋值/返回路径产生兼容旧测试的诊断。包装目标和原始目标已由
   数值条件提升 + 外层装箱/拆箱覆盖，这里不重复进入。 */
static AstTypeRef type_of_poly_cond(Sema *S, AstExpr *e, AstTypeRef expected) {
    if (expected.kind != AST_TY_OBJECT || !expected.cls ||
        unboxed_type_ref(expected).kind != AST_TY_VOID) {
        return type_of(S, e);
    }

    AstExpr *cond = e->u.cond.cond;
    AstTypeRef ct = type_of(S, cond);
    if (S->failed) return ast_ty_builtin(AST_TY_VOID);
    AstTypeRef cond_prim = unboxed_type_ref(ct);
    if (ct.kind != AST_TY_BOOL && cond_prim.kind != AST_TY_BOOL)
        return type_of(S, e);

    AstExpr **branches[2] = {&e->u.cond.then_expr, &e->u.cond.else_expr};
    AstTypeRef branch_types[2];
    for (int i = 0; i < 2; i++) {
        /* 嵌套条件本身也是 poly 表达式：把同一个外层目标继续向下传播，
           避免内层先按自然 lub 合并成另一个公共接口。 */
        if ((*branches[i])->kind == AST_EX_COND)
            branch_types[i] = type_of_expected(S, *branches[i], expected);
        else
            branch_types[i] = type_of(S, *branches[i]);
        if (S->failed) return ast_ty_builtin(AST_TY_VOID);
        /* 原始/包装混合数值三元继续走既有拆箱提升与外层装箱适配；
           数组分支也按引用处理，才能把 Serializable/Cloneable 目标继续下传。 */
        if (!is_ref_type(branch_types[i]) ||
            unboxed_type_ref(branch_types[i]).kind != AST_TY_VOID ||
            !ty_assignable(S, expected, branch_types[i])) {
            return type_of(S, e);
        }
    }

    /* 自然 lub 已经是目标子类型时，旧的三元汇合 + 赋值适配路径更稳定，
       不额外插入目标 checkcast。只有数组/多公共接口选择了更宽类型等场景才
       在这里按目标类型改写。 */
    AstTypeRef natural_join;
    int b0_null = branch_types[0].kind == AST_TY_OBJECT &&
                  !branch_types[0].cls;
    int b1_null = branch_types[1].kind == AST_TY_OBJECT &&
                  !branch_types[1].cls;
    if (!b0_null && ty_assignable(S, branch_types[0], branch_types[1])) {
        natural_join = branch_types[0];
    } else if (!b1_null && ty_assignable(S, branch_types[1], branch_types[0])) {
        natural_join = branch_types[1];
    } else if (b0_null && is_ref_type(branch_types[1])) {
        natural_join = branch_types[1];
    } else if (b1_null && is_ref_type(branch_types[0])) {
        natural_join = branch_types[0];
    } else {
        natural_join = reference_lub_type(S, branch_types[0], branch_types[1]);
    }
    if (is_ref_type(natural_join) &&
        ty_assignable(S, expected, natural_join)) {
        return type_of(S, e);
    }

    if (ct.kind != AST_TY_BOOL &&
        adapt_unbox_expr(S, &e->u.cond.cond, ast_ty_builtin(AST_TY_BOOL)) != 0)
        return ast_ty_builtin(AST_TY_VOID);

    for (int i = 0; i < 2; i++) {
        AstExpr **bp = branches[i];
        if (adapt_assignment_expr(S, bp, expected, 0) != 0)
            return ast_ty_builtin(AST_TY_VOID);
        AstTypeRef bt = (*bp)->ty;
        if (!ty_assignable(S, expected, bt))
            return type_of(S, e);
        /* 两个不同数组的自然合并类型常是 Object，但其组件不同时无法形成
           Serializable/Cloneable 统一验证帧；按目标类型补 checkcast。 */
        if (((bt.kind == AST_TY_OBJECT && bt.cls) || ast_ty_is_array(bt)) &&
            !ty_same(bt, expected) &&
            synthesize_reference_cast(S, bp, expected) != 0) {
            return ast_ty_builtin(AST_TY_VOID);
        }
    }

    e->ty = expected;
    return expected;
}

static AstTypeRef switch_join_type(Sema *S, AstTypeRef a, AstTypeRef b) {
    if (a.kind == AST_TY_VOID) return b;
    if (b.kind == AST_TY_VOID) return a;
    if (ty_same(a, b)) return a;
    int ac = numeric_category(a), bc = numeric_category(b);
    if (ac >= 0 && bc >= 0 && a.kind != AST_TY_BOOL && b.kind != AST_TY_BOOL) {
        int m = ac > bc ? ac : bc;
        if (m == 3) return ast_ty_builtin(AST_TY_DOUBLE);
        if (m == 2) return ast_ty_builtin(AST_TY_FLOAT);
        if (m == 1) return ast_ty_builtin(AST_TY_LONG);
        return ast_ty_builtin(AST_TY_INT);
    }
    if (!is_ref_type(a)) a = boxed_type_ref(a);
    if (!is_ref_type(b)) b = boxed_type_ref(b);
    if (a.kind == AST_TY_VOID || b.kind == AST_TY_VOID)
        return ast_ty_object("java/lang/Object");
    if (ty_same(a, b)) return a;
    AstTypeRef lub = reference_lub_type(S, a, b);
    if (lub.kind != AST_TY_VOID) return lub;
    if (a.kind == AST_TY_STRING && b.kind == AST_TY_STRING)
        return ast_ty_builtin(AST_TY_STRING);
    return ast_ty_object("java/lang/Object");
}

static int scan_switch_yields(Sema *S, const AstStmt *s, AstTypeRef *res, int *has) {
    if (!s || S->failed) return 0;
    switch (s->kind) {
        case AST_ST_YIELD: {
            AstTypeRef t = type_of(S, s->expr);
            if (S->failed) return -1;
            *res = switch_join_type(S, *res, t);
            *has = 1;
            return 0;
        }
        case AST_ST_BLOCK:
            for (int i = 0; i < s->then_block.count; i++) {
                if (scan_switch_yields(S, &s->then_block.items[i], res, has) != 0)
                    return -1;
            }
            return 0;
        case AST_ST_IF:
            for (int i = 0; i < s->then_block.count; i++)
                if (scan_switch_yields(S, &s->then_block.items[i], res, has) != 0)
                    return -1;
            for (int i = 0; i < s->else_block.count; i++)
                if (scan_switch_yields(S, &s->else_block.items[i], res, has) != 0)
                    return -1;
            return 0;
        case AST_ST_WHILE:
        case AST_ST_DO:
            for (int i = 0; i < s->then_block.count; i++)
                if (scan_switch_yields(S, &s->then_block.items[i], res, has) != 0)
                    return -1;
            return 0;
        case AST_ST_FOR:
            for (int i = 0; i < s->for_body.count; i++)
                if (scan_switch_yields(S, &s->for_body.items[i], res, has) != 0)
                    return -1;
            return 0;
        case AST_ST_SWITCH:
            for (int i = 0; i < s->case_count; i++) {
                for (int j = 0; j < s->cases[i].body.count; j++)
                    if (scan_switch_yields(S, &s->cases[i].body.items[j], res, has) != 0)
                        return -1;
            }
            return 0;
        case AST_ST_LABEL:
            return s->labeled_stmt
                       ? scan_switch_yields(S, s->labeled_stmt, res, has) : 0;
        case AST_ST_TRY:
            for (int i = 0; i < s->try_block.count; i++)
                if (scan_switch_yields(S, &s->try_block.items[i], res, has) != 0)
                    return -1;
            for (int i = 0; i < s->catch_count; i++)
                for (int j = 0; j < s->catches[i].body.count; j++)
                    if (scan_switch_yields(S, &s->catches[i].body.items[j], res, has) != 0)
                        return -1;
            if (s->has_finally)
                for (int i = 0; i < s->finally_block.count; i++)
                    if (scan_switch_yields(S, &s->finally_block.items[i], res, has) != 0)
                        return -1;
            return 0;
        default:
            return 0;
    }
}

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

/* 按目标数组类型检查 { ... }：元素按目标组件类型传播（支持嵌套初始化器）。 */
static AstTypeRef type_array_init(Sema *S, AstExpr *e, AstTypeRef expected) {
    if (!e || e->kind != AST_EX_ARRAY_INIT) return ast_ty_builtin(AST_TY_VOID);
    if (!ast_ty_is_array(expected)) {
        fail_at(S, e->line, e->col, "array initializer requires array target type");
        return ast_ty_builtin(AST_TY_VOID);
    }
    AstTypeRef elem = ast_ty_element(expected);
    for (int i = 0; i < e->u.array_init.count; i++) {
        AstExpr *item = e->u.array_init.items[i];
        if (!item) continue;
        if (item->kind == AST_EX_ARRAY_INIT) {
            if (!ast_ty_is_array(elem)) {
                fail_at(S, item->line, item->col,
                        "nested array initializer requires array element type");
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (type_array_init(S, item, elem).kind == AST_TY_VOID && S->failed)
                return ast_ty_builtin(AST_TY_VOID);
            continue;
        }
        AstTypeRef got = type_of_expected(S, item, elem);
        if (S->failed) return ast_ty_builtin(AST_TY_VOID);
        if (!ty_assignable(S, elem, got)) {
            fail_at(S, item->line, item->col,
                    "incompatible element type in array initializer");
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (adapt_assignment_expr(S, &e->u.array_init.items[i], elem, 0) != 0)
            return ast_ty_builtin(AST_TY_VOID);
    }
    e->ty = expected;
    return expected;
}

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected) {
    if (!e || S->failed) return ast_ty_builtin(AST_TY_VOID);
    if (e->kind == AST_EX_LAMBDA) return type_lambda(S, e, expected);
    if (e->kind == AST_EX_METHOD_REF) return type_method_ref(S, e, expected);
    if (e->kind == AST_EX_COND && expected.kind != AST_TY_VOID)
        return type_of_poly_cond(S, e, expected);
    if (e->kind == AST_EX_ARRAY_INIT)
        return type_array_init(S, e, expected);
    return type_of(S, e);
}

static AstTypeRef type_of(Sema *S, AstExpr *e) {
    if (!e || S->failed) return ast_ty_builtin(AST_TY_VOID);
    switch (e->kind) {
        case AST_EX_INT:
            e->ty = ast_ty_builtin(AST_TY_INT);
            return e->ty;
        case AST_EX_CHAR:
            e->ty = ast_ty_builtin(AST_TY_CHAR);
            return e->ty;
        case AST_EX_LONG:
            e->ty = ast_ty_builtin(AST_TY_LONG);
            return e->ty;
        case AST_EX_FLOAT:
            e->ty = ast_ty_builtin(AST_TY_FLOAT);
            return e->ty;
        case AST_EX_DOUBLE:
            e->ty = ast_ty_builtin(AST_TY_DOUBLE);
            return e->ty;
        case AST_EX_BOOL:
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        case AST_EX_STRING:
            e->ty = ast_ty_builtin(AST_TY_STRING);
            return e->ty;
        case AST_EX_NEW_OBJECT: {
            e->u.new_object.varargs_pack_from = -1;
            e->u.new_object.varargs_elem = ast_ty_builtin(AST_TY_VOID);
            if (prepare_call_arg_types(S, e->u.new_object.args,
                                       e->u.new_object.arg_count) != 0)
                return ast_ty_builtin(AST_TY_VOID);
            const char *cls = e->u.new_object.cls;
            if (check_instantiable(S, cls, e->line, e->col) != 0) {
                return ast_ty_builtin(AST_TY_VOID);
            }
            free(e->u.new_object.desc);
            e->u.new_object.desc = NULL;
            if (class_index(S, cls) < 0) {
                char *desc = NULL;
                int pack_from = -1;
                AstTypeRef pack_elem;
                if (check_external_ctor_call(S, cls,
                                             e->u.new_object.args,
                                             e->u.new_object.arg_count,
                                             e->line, e->col, 1, &desc,
                                             &pack_from, &pack_elem) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.new_object.desc = desc;
                e->u.new_object.varargs_pack_from = pack_from;
                e->u.new_object.varargs_elem = pack_elem;
            } else {
                MethodRef mr;
                if (!cls || !ctor_lookup(S, cls, e->u.new_object.args,
                                         e->u.new_object.arg_count, &mr)) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "no suitable constructor in '%s'",
                             cls ? cls : "?");
                    fail_at(S, e->line, e->col, msg);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (access_check(S, mr.method->access, mr.owner->name, cls,
                                 e->line, e->col) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_args_against(S, e->u.new_object.args,
                                       e->u.new_object.arg_count, mr.method,
                                       e->line, e->col) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_ast_method_throws(S, mr.method, e->line, e->col) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.new_object.varargs_pack_from = varargs_pack_start(
                    S, mr.method, e->u.new_object.args,
                    e->u.new_object.arg_count, &e->u.new_object.varargs_elem);
                e->u.new_object.desc = build_ast_descriptor(S, mr.method);
                if (!e->u.new_object.desc) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }
            e->ty = ast_ty_object(cls);
            return e->ty;
        }
        case AST_EX_SUPER:
            /* 类型已由 resolve 填好（直接父类） */
            return e->ty;
        case AST_EX_IFACE_SUPER:
            /* 类型已由 resolve 填好（点名的接口） */
            return e->ty;
        case AST_EX_FIELD: {
            /* Type.NAME：resolve 期已解析成静态字段访问 */
            if (e->u.field.is_static) {
                if (e->u.field.decl_owner &&
                    class_index(S, e->u.field.decl_owner) < 0) {
                    ExternalFieldHit fh;
                    if (resolve_external_field(S, e->u.field.decl_owner,
                                               e->u.field.name, &fh) != 0 ||
                        !fh.is_static) {
                        external_field_hit_free(&fh);
                        fail_at(S, e->line, e->col, "unknown static field");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    e->ty = ext_generic_field_type(S, e->u.field.decl_owner, NULL, &fh);
                    free(e->u.field.desc);
                    e->u.field.desc = dup_text(fh.desc);
                    external_field_hit_free(&fh);
                    return e->ty;
                }
                FieldRef sfr;
                if (!field_lookup(S, e->u.field.decl_owner, e->u.field.name, &sfr) ||
                    !sfr.field->is_static) {
                    fail_at(S, e->line, e->col, "unknown static field");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = sfr.field->type;
                return e->ty;
            }
            AstTypeRef ot = type_of(S, e->u.field.object);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (ot.kind == AST_TY_OBJECT && ot.cls &&
                class_index(S, ot.cls) < 0) {
                ExternalFieldHit fh;
                if (resolve_external_field(S, ot.cls, e->u.field.name, &fh) != 0) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                             e->u.field.name ? e->u.field.name : "?");
                    fail_at(S, e->line, e->col, msg);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (fh.is_static) {
                    external_field_hit_free(&fh);
                    fail_at(S, e->line, e->col,
                            "static field accessed through instance");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = ext_generic_field_type(S, ot.cls, ot.sig, &fh);
                free(e->u.field.decl_owner);
                free(e->u.field.desc);
                e->u.field.decl_owner = dup_text(fh.decl_owner);
                e->u.field.desc = dup_text(fh.desc);
                external_field_hit_free(&fh);
                return e->ty;
            }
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
            if (adapt_unbox_operand(S, &e->u.operand) != 0)
                return ast_ty_builtin(AST_TY_VOID);
            t = e->u.operand->ty;
            if (t.kind == AST_TY_LONG) {
                e->ty = ast_ty_builtin(AST_TY_LONG);
                return e->ty;
            }
            if (t.kind == AST_TY_FLOAT) {
                e->ty = ast_ty_builtin(AST_TY_FLOAT);
                return e->ty;
            }
            if (t.kind == AST_TY_DOUBLE) {
                e->ty = ast_ty_builtin(AST_TY_DOUBLE);
                return e->ty;
            }
            if (!is_integral_type(t)) {
                fail_at(S, e->line, e->col,
                        "unary minus requires int, long, float, or double");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_INT);
            return e->ty;
        }
        case AST_EX_BITNOT: {
            AstTypeRef t = type_of(S, e->u.operand);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (adapt_unbox_operand(S, &e->u.operand) != 0)
                return ast_ty_builtin(AST_TY_VOID);
            t = e->u.operand->ty;
            if (!is_integral_type(t)) {
                fail_at(S, e->line, e->col, "bitwise not requires int");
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
            if (adapt_unbox_operand(S, &e->u.bin.lhs) != 0 ||
                adapt_unbox_operand(S, &e->u.bin.rhs) != 0) {
                return ast_ty_builtin(AST_TY_VOID);
            }
            l = e->u.bin.lhs->ty;
            r = e->u.bin.rhs->ty;
            /* 任一侧是 String 时，+ 是拼接（JLS 15.18.1），结果仍是 String */
            if (l.kind == AST_TY_STRING || r.kind == AST_TY_STRING) {
                if (e->u.bin.op != AST_OP_ADD) {
                    fail_at(S, e->line, e->col,
                            "only + can concatenate strings");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                AstTypeRef other = (l.kind == AST_TY_STRING) ? r : l;
                if (other.kind != AST_TY_STRING &&
                    numeric_category(other) < 0 &&
                    other.kind != AST_TY_BOOL) {
                    fail_at(S, e->line, e->col,
                            "string concatenation requires a numeric, boolean, or String operand");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = ast_ty_builtin(AST_TY_STRING);
                return e->ty;
            }
            /* 移位：左操作数 int/long，右操作数必须是整数；窄整数按 int 运算。 */
            if (is_shift_op(e->u.bin.op)) {
                if (!is_integral_type(r)) {
                    fail_at(S, e->line, e->col, "shift count requires int");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (l.kind == AST_TY_LONG) {
                    e->ty = ast_ty_builtin(AST_TY_LONG);
                    return e->ty;
                }
                if (!is_integral_type(l)) {
                    fail_at(S, e->line, e->col, "shift requires int or long left operand");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = ast_ty_builtin(AST_TY_INT);
                return e->ty;
            }

            int lc = numeric_category(l);
            int rc = numeric_category(r);
            if (lc < 0 || rc < 0) {
                fail_at(S, e->line, e->col,
                        is_bit_op(e->u.bin.op)
                            ? "bitwise requires matching int or long operands"
                            : "arithmetic requires numeric operands");
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (is_bit_op(e->u.bin.op) && (lc >= 2 || rc >= 2)) {
                fail_at(S, e->line, e->col,
                        "bitwise requires int or long operands");
                return ast_ty_builtin(AST_TY_VOID);
            }

            AstType result_kind;
            if (lc == 3 || rc == 3) result_kind = AST_TY_DOUBLE;
            else if (!is_bit_op(e->u.bin.op) && (lc == 2 || rc == 2))
                result_kind = AST_TY_FLOAT;
            else if (lc == 1 || rc == 1) result_kind = AST_TY_LONG;
            else result_kind = AST_TY_INT;

            AstTypeRef result = ast_ty_builtin(result_kind);
            if (adapt_numeric_expr(S, &e->u.bin.lhs, result) != 0 ||
                adapt_numeric_expr(S, &e->u.bin.rhs, result) != 0) {
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = result;
            return e->ty;
        }
        case AST_EX_CMP: {
            AstTypeRef l = type_of(S, e->u.cmp.lhs);
            AstTypeRef r = type_of(S, e->u.cmp.rhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            e->u.cmp.is_ref = 0;

            /* 原始类型与包装类型比较时按值比较，先拆包装侧；两个包装引用仍保留引用比较。 */
            if (unboxed_type_ref(l).kind == AST_TY_VOID &&
                numeric_category(l) >= 0) {
                if (adapt_unbox_expr(S, &e->u.cmp.rhs, l) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (unboxed_type_ref(r).kind == AST_TY_VOID &&
                       numeric_category(r) >= 0) {
                if (adapt_unbox_expr(S, &e->u.cmp.lhs, r) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (l.kind == AST_TY_BOOL) {
                if (adapt_unbox_expr(S, &e->u.cmp.rhs, l) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (r.kind == AST_TY_BOOL) {
                if (adapt_unbox_expr(S, &e->u.cmp.lhs, r) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            }
            l = e->u.cmp.lhs->ty;
            r = e->u.cmp.rhs->ty;

            /* == / !=：两端皆引用（含 null）→ 引用比较；否则须数值 */
            if (e->u.cmp.op == AST_CMP_EQ || e->u.cmp.op == AST_CMP_NE) {
                int lref = is_ref_type(l) || (l.kind == AST_TY_OBJECT && !l.cls);
                int rref = is_ref_type(r) || (r.kind == AST_TY_OBJECT && !r.cls);
                if (lref && rref) {
                    e->u.cmp.is_ref = 1;
                    e->ty = ast_ty_builtin(AST_TY_BOOL);
                    return e->ty;
                }
                if (lref || rref) {
                    fail_at(S, e->line, e->col,
                            "comparison between reference and numeric types");
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }
            int lc = numeric_category(l);
            int rc = numeric_category(r);
            if (lc >= 0 && rc >= 0) {
                AstType kind;
                if (lc == 3 || rc == 3) kind = AST_TY_DOUBLE;
                else if (lc == 2 || rc == 2) kind = AST_TY_FLOAT;
                else if (lc == 1 || rc == 1) kind = AST_TY_LONG;
                else kind = AST_TY_INT;
                AstTypeRef promoted = ast_ty_builtin(kind);
                if (adapt_numeric_expr(S, &e->u.cmp.lhs, promoted) != 0 ||
                    adapt_numeric_expr(S, &e->u.cmp.rhs, promoted) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = ast_ty_builtin(AST_TY_BOOL);
                return e->ty;
            }
            if (!is_int_type(l) || !is_int_type(r)) {
                fail_at(S, e->line, e->col, "comparison requires matching numeric operands");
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
        case AST_EX_COND: {
            AstTypeRef ct = type_of(S, e->u.cond.cond);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            AstTypeRef tt = type_of(S, e->u.cond.then_expr);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            AstTypeRef et = type_of(S, e->u.cond.else_expr);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);

            if (ct.kind != AST_TY_BOOL) {
                AstTypeRef ct_unboxed = unboxed_type_ref(ct);
                if (ct_unboxed.kind == AST_TY_BOOL) {
                    if (adapt_unbox_expr(S, &e->u.cond.cond,
                                          ast_ty_builtin(AST_TY_BOOL)) != 0)
                        return ast_ty_builtin(AST_TY_VOID);
                    ct = ast_ty_builtin(AST_TY_BOOL);
                }
            }
            if (ct.kind != AST_TY_BOOL) {
                fail_at(S, e->u.cond.cond->line, e->u.cond.cond->col,
                        "conditional expression condition must be boolean");
                return ast_ty_builtin(AST_TY_VOID);
            }

            /* 混合三元分支：一侧是原始数值/boolean，另一侧是精确包装类型时，
               先拆包装侧，随后复用普通数值提升或 boolean 分支检查。 */
            AstTypeRef tt_unboxed = unboxed_type_ref(tt);
            AstTypeRef et_unboxed = unboxed_type_ref(et);
            if (numeric_category(tt) >= 0 && numeric_category(et) < 0 &&
                numeric_category(et_unboxed) >= 0) {
                if (adapt_unbox_expr(S, &e->u.cond.else_expr, tt) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (numeric_category(et) >= 0 && numeric_category(tt) < 0 &&
                       numeric_category(tt_unboxed) >= 0) {
                if (adapt_unbox_expr(S, &e->u.cond.then_expr, et) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (tt.kind == AST_TY_BOOL && et.kind == AST_TY_OBJECT &&
                       et_unboxed.kind == AST_TY_BOOL) {
                if (adapt_unbox_expr(S, &e->u.cond.else_expr, tt) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (et.kind == AST_TY_BOOL && tt.kind == AST_TY_OBJECT &&
                       tt_unboxed.kind == AST_TY_BOOL) {
                if (adapt_unbox_expr(S, &e->u.cond.then_expr, et) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            } else if (numeric_category(tt) < 0 && numeric_category(et) < 0 &&
                       numeric_category(tt_unboxed) >= 0 &&
                       numeric_category(et_unboxed) >= 0 &&
                       tt_unboxed.kind != et_unboxed.kind) {
                /* 不同数值包装类型相遇时按 JLS 数值条件表达式双侧拆箱并提升；
                   同类型包装分支保留引用结果，避免改变 null/对象同一性语义。 */
                if (adapt_unbox_operand(S, &e->u.cond.then_expr) != 0 ||
                    adapt_unbox_operand(S, &e->u.cond.else_expr) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }

            tt = e->u.cond.then_expr->ty;
            et = e->u.cond.else_expr->ty;

            AstTypeRef result;
            int tn = numeric_category(tt);
            int en = numeric_category(et);
            if (tn >= 0 && en >= 0) {
                if (tt.kind == et.kind) {
                    result = tt;
                } else {
                    int mc = tn > en ? tn : en;
                    AstType rk = AST_TY_INT;
                    if (mc == 3) rk = AST_TY_DOUBLE;
                    else if (mc == 2) rk = AST_TY_FLOAT;
                    else if (mc == 1) rk = AST_TY_LONG;
                    result = ast_ty_builtin(rk);
                }
                if (adapt_numeric_ex(S, &e->u.cond.then_expr, result, 0) != 0 ||
                    adapt_numeric_ex(S, &e->u.cond.else_expr, result, 0) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
            } else if (tt.kind == AST_TY_BOOL && et.kind == AST_TY_BOOL) {
                result = ast_ty_builtin(AST_TY_BOOL);
            } else {
                int tt_null = tt.kind == AST_TY_OBJECT && !tt.cls;
                int et_null = et.kind == AST_TY_OBJECT && !et.cls;
                if (!tt_null && ty_assignable(S, tt, et)) {
                    result = tt;
                } else if (!et_null && ty_assignable(S, et, tt)) {
                    result = et;
                } else if (tt_null && is_ref_type(et)) {
                    result = et;
                } else if (et_null && is_ref_type(tt)) {
                    result = tt;
                } else if (is_ref_type(tt) && is_ref_type(et)) {
                    result = reference_lub_type(S, tt, et);
                } else {
                    fail_at(S, e->line, e->col,
                            "conditional expression branch types are incompatible");
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }

            /* 引用条件结果可能是 Number/Object 等超类型；若某一侧仍是原始值，
               需要先装箱，保证两个分支在字节码层都是引用栈类型。精确包装混合
               通常已在上面拆箱并走数值条件表达式，这里处理装箱后引用宽化。 */
            if (result.kind == AST_TY_OBJECT) {
                if (adapt_boxing_expr(S, &e->u.cond.then_expr, result) != 0 ||
                    adapt_boxing_expr(S, &e->u.cond.else_expr, result) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }

                /* StackMap 生成器不自行计算完整 JLS lub，且局部槽会按实际存入
                   类型流敏感收窄：即使分支 AST 声明类型与 result 相同，局部槽帧
                   也可能是更具体的 Integer，而方法调用帧是 Number。这里统一把
                   非 null 引用分支 checkcast 到 result，保证汇合帧类型一致。 */
                AstExpr **branch_ptrs[2] = {
                    &e->u.cond.then_expr, &e->u.cond.else_expr
                };
                if (result.cls) {
                    for (int i = 0; i < 2; i++) {
                        AstExpr **bp = branch_ptrs[i];
                        AstExpr *branch = *bp;
                        int already_result_cast = branch &&
                            branch->kind == AST_EX_CAST &&
                            ty_same(branch->ty, result);
                        if (already_result_cast) continue;
                        if (branch->ty.kind == AST_TY_OBJECT && branch->ty.cls &&
                            synthesize_reference_cast(S, bp, result) != 0) {
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                    }
                }
            }

            e->ty = result;
            return result;
        }
        case AST_EX_INCDEC: {
            AstExpr *target = e->u.incdec.operand;
            AstTypeRef vt = type_of(S, target);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (numeric_category(vt) < 0 || vt.kind == AST_TY_BOOL) {
                fail_at(S, e->line, e->col,
                        "increment/decrement operand must be numeric");
                return ast_ty_builtin(AST_TY_VOID);
            }

            if (target->kind == AST_EX_NAME) {
                int idx = locals_find(&S->locals, target->u.name.name);
                if (idx >= 0) {
                    if (S->locals.finals[idx]) {
                        fail_at(S, e->line, e->col,
                                "cannot assign a value to final variable");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                } else {
                    FieldRef fr;
                    if (!field_lookup(S, S->cls->name, target->u.name.name, &fr)) {
                        fail_at(S, e->line, e->col, "unknown variable");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (check_final_field_write(S, e->line, e->col, &fr) != 0) {
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                }
            } else if (target->kind == AST_EX_FIELD) {
                FieldRef fr;
                const char *owner = target->u.field.decl_owner
                    ? target->u.field.decl_owner
                    : (target->u.field.object &&
                       target->u.field.object->ty.kind == AST_TY_OBJECT
                        ? target->u.field.object->ty.cls : S->cls->name);
                if (!field_lookup(S, owner, target->u.field.name, &fr)) {
                    fail_at(S, e->line, e->col, "unknown field");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_final_field_write(S, e->line, e->col, &fr) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
            } else if (target->kind != AST_EX_ARRAY_LOAD) {
                fail_at(S, e->line, e->col,
                        "increment/decrement operand must be a variable");
                return ast_ty_builtin(AST_TY_VOID);
            }

            e->ty = vt;
            return vt;
        }
        case AST_EX_CALL: {
            e->u.call.varargs_pack_from = -1; /* 默认不打包；命中 varargs 后再改 */
            if (prepare_call_arg_types(S, e->u.call.args,
                                       e->u.call.arg_count) != 0)
                return ast_ty_builtin(AST_TY_VOID);
            free(e->u.call.desc);
            e->u.call.desc = NULL;

            /* 1) 限定类名调用 Foo.bar() */
            if (e->u.call.owner) {
                int oi = class_index(S, e->u.call.owner);
                if (oi >= 0) {
                    MethodRef mr;
                    if (!method_lookup(S, e->u.call.owner, e->u.call.name, e->u.call.args,
                                       e->u.call.arg_count, &mr)) {
                        char msg[192];
                        snprintf(msg, sizeof(msg), "unknown method '%s.%s'",
                                 e->u.call.owner, e->u.call.name);
                        fail_at(S, e->line, e->col, msg);
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (!mr.method->is_static) {
                        char msg[192];
                        snprintf(msg, sizeof(msg),
                                 "non-static method '%s()' cannot be referenced "
                                 "from a static context",
                                 e->u.call.name);
                        fail_at(S, e->line, e->col, msg);
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (method_access_check(S, e, mr.owner->name,
                                            mr.method->access) != 0) {
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (check_call_args(S, e, mr.method) != 0) {
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (check_ast_method_throws(S, mr.method, e->line, e->col) != 0) {
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    call_set_varargs_pack(S, e, mr.method);
                    e->u.call.decl_owner = dup_text(mr.owner->name);
                    e->u.call.desc = build_ast_descriptor(S, mr.method);
                    if (!e->u.call.decl_owner || !e->u.call.desc) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    e->u.call.invoke_kind = AST_CALL_STATIC;
                    e->u.call.owner_iface = S->classes[oi].decl->is_interface;
                    e->ty = mr.method->return_type;
                    return e->ty;
                }
                /* classpath 上的类（例如 JDK 静态方法或预编译辅助类） */
                ExternalMethodHit hit;
                if (resolve_external_static_method(S, e->u.call.owner,
                                                   e->u.call.name,
                                                   e->u.call.args,
                                                   e->u.call.arg_count,
                                                   &hit) != 0) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "unknown method '%s.%s'",
                             e->u.call.owner, e->u.call.name);
                    fail_at(S, e->line, e->col, msg);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                char what[192];
                snprintf(what, sizeof(what), "%s()", e->u.call.name);
                if (access_check(S, hit.access, hit.decl_owner, what,
                                 e->line, e->col) != 0) {
                    external_method_hit_free(&hit);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                AstMethod tmp;
                if (external_desc_to_ast_method(S, hit.desc, hit.flags, &tmp) != 0) {
                    external_method_hit_free(&hit);
                    fail_at(S, e->line, e->col, "unknown method call");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                ext_generic_apply_method(S, &hit, e->u.call.owner, NULL,
                                         e->u.call.args, e->u.call.arg_count,
                                         &tmp);
                if (check_call_args(S, e, &tmp) != 0) {
                    free(tmp.params);
                    external_method_hit_free(&hit);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_checked_exception_names(S, hit.throws_names,
                                                  hit.throws_count,
                                                  e->line, e->col) != 0) {
                    free(tmp.params);
                    external_method_hit_free(&hit);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                ext_generic_infer_poly_returns(
                    S, &hit, e->u.call.owner, NULL,
                    e->u.call.args, e->u.call.arg_count, &tmp);
                call_set_varargs_pack(S, e, &tmp);
                e->ty = tmp.return_type;
                free(tmp.params);
                {
                    char *owner_copy = dup_text(hit.decl_owner);
                    char *desc_copy = hit.desc;
                    free(hit.decl_owner);
                    for (int ti = 0; ti < hit.throws_count; ti++)
                        free(hit.throws_names[ti]);
                    free(hit.throws_names);
                    if (!owner_copy) {
                        free(desc_copy);
                        fail_at(S, e->line, e->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    free(e->u.call.decl_owner);
                    e->u.call.decl_owner = owner_copy;
                    free(e->u.call.desc);
                    e->u.call.desc = desc_copy;
                }
                e->u.call.invoke_kind = AST_CALL_STATIC;
                e->u.call.owner_iface = hit.is_interface_owner;
                return e->ty;
            }

            /* 2) 显式接收者：obj.m(...) / super.m(...) / I.super.m(...) */
            if (e->u.call.receiver) {
                if (e->u.call.receiver->kind == AST_EX_IFACE_SUPER) {
                    return resolve_iface_super_call(S, e);
                }
                AstTypeRef rt = type_of(S, e->u.call.receiver);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                MethodRef mr;
                int unit_recv = (rt.kind == AST_TY_OBJECT && rt.cls &&
                                 class_index(S, rt.cls) >= 0);
                if (!unit_recv) {
                    /* classpath / Bootstrap 上的外部类：没有 AST，按 class 文件描述符解析。
                       String 也是这条路径（java/lang/String.class）的特例。 */
                    const char *ext_owner = NULL;
                    if (rt.kind == AST_TY_STRING) {
                        ext_owner = "java/lang/String";
                    } else if (rt.kind == AST_TY_OBJECT && rt.cls &&
                               class_index(S, rt.cls) < 0) {
                        ext_owner = rt.cls;
                    }
                    ExternalMethodHit hit;
                    if (ext_owner &&
                        resolve_external_instance_method(S, ext_owner,
                                                         e->u.call.name,
                                                         e->u.call.args,
                                                         e->u.call.arg_count,
                                                         &hit) == 0) {
                        if (hit.is_static) {
                            free(hit.desc);
                            free(hit.decl_owner);
                            fail_at(S, e->line, e->col,
                                    "static method called on instance");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        char what[192];
                        snprintf(what, sizeof(what), "%s()", e->u.call.name);
                        if (access_check(S, hit.access, hit.decl_owner, what,
                                         e->line, e->col) != 0) {
                            free(hit.desc);
                            free(hit.decl_owner);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        AstMethod tmp;
                        if (external_desc_to_ast_method(S, hit.desc, hit.flags,
                                                        &tmp) != 0) {
                            free(hit.desc);
                            free(hit.decl_owner);
                            fail_at(S, e->line, e->col, "unknown method call");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        ext_generic_apply_method(S, &hit, ext_owner, rt.sig,
                                                 e->u.call.args,
                                                 e->u.call.arg_count, &tmp);
                        if (check_call_args(S, e, &tmp) != 0) {
                            free(tmp.params);
                            free(hit.desc);
                            free(hit.decl_owner);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        if (check_checked_exception_names(S, hit.throws_names,
                                                          hit.throws_count,
                                                          e->line, e->col) != 0) {
                            free(tmp.params);
                            free(hit.desc);
                            free(hit.decl_owner);
                            for (int ti = 0; ti < hit.throws_count; ti++)
                                free(hit.throws_names[ti]);
                            free(hit.throws_names);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        ext_generic_infer_poly_returns(
                            S, &hit, ext_owner, rt.sig,
                            e->u.call.args, e->u.call.arg_count, &tmp);
                        call_set_varargs_pack(S, e, &tmp);
                        e->ty = tmp.return_type;
                        free(tmp.params);
                        e->u.call.decl_owner = dup_text(ext_owner);
                        if (!e->u.call.decl_owner) {
                            free(hit.desc);
                            free(hit.decl_owner);
                            fail_at(S, e->line, e->col, "out of memory");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        e->u.call.desc = hit.desc;
                        /* 接收者静态类型是接口时用 invokeinterface；类接收者继承到的
                           接口默认方法仍走 invokevirtual，由 VM 的默认方法选择兜底。
                           super.m() 必须静态绑定到直接父类，否则子类覆写会被虚分派递归命中。 */
                        int invoke_iface = hit.is_interface_owner &&
                                           hit.receiver_is_interface;
                        int invoke_super =
                            e->u.call.receiver->kind == AST_EX_SUPER;
                        if (invoke_iface) {
                            e->u.call.invoke_kind = AST_CALL_INTERFACE;
                        } else if (invoke_super) {
                            e->u.call.invoke_kind = AST_CALL_SPECIAL;
                        } else {
                            e->u.call.invoke_kind = AST_CALL_VIRTUAL;
                        }
                        e->u.call.owner_iface = invoke_iface;
                        free(hit.decl_owner);
                        for (int ti = 0; ti < hit.throws_count; ti++)
                            free(hit.throws_names[ti]);
                        free(hit.throws_names);
                        return e->ty;
                    }
                    if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                    fail_at(S, e->line, e->col, "unknown method call");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (!method_lookup(S, rt.cls, e->u.call.name, e->u.call.args,
                                   e->u.call.arg_count, &mr)) {
                    int special = e->u.call.receiver->kind == AST_EX_SUPER;
                    int ext_rc = apply_external_inherited_lookup(
                        S, e, rt.cls, rt.cls, special);
                    if (ext_rc > 0) return e->ty;
                    if (ext_rc < 0 || S->failed) {
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    fail_at(S, e->line, e->col, "unknown method call");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (mr.method->is_static) {
                    fail_at(S, e->line, e->col, "static method called on instance");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (method_access_check(S, e, mr.owner->name,
                                        mr.method->access) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_call_args(S, e, mr.method) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_ast_method_throws(S, mr.method, e->line, e->col) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                call_set_varargs_pack(S, e, mr.method);
                /* super.m() 与 private 方法都是「静态绑定」，
                   正是 JVM 把 invokespecial 留给它们的原因（JVMS 6.5）。 */
                int is_special = e->u.call.receiver->kind == AST_EX_SUPER ||
                                 mr.method->access == AST_ACCESS_PRIVATE;
                /* JVMS 4.4.2：常量池里的 owner 是「限定类型」（qualifying type），
                   也就是接收者的静态类型；接口类型必须配 InterfaceMethodref，
                   所以这里同时决定了发 invokevirtual 还是 invokeinterface。 */
                e->u.call.decl_owner = dup_text(
                    is_special ? mr.owner->name
                               : (rt.cls ? rt.cls : mr.owner->name));
                e->u.call.desc = build_ast_descriptor(S, mr.method);
                if (!e->u.call.decl_owner || !e->u.call.desc) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (is_special) {
                    e->u.call.invoke_kind = AST_CALL_SPECIAL;
                } else if (class_is_interface(S, class_index(S, rt.cls))) {
                    e->u.call.invoke_kind = AST_CALL_INTERFACE;
                } else {
                    e->u.call.invoke_kind = AST_CALL_VIRTUAL;
                }
                e->ty = mr.method->return_type;
                return e->ty;
            }

            /* 3) 无限定名：本类或父类里的方法；直接父类在 classpath 时走外部解析 */
            MethodRef mr;
            if (!method_lookup(S, S->cls->name, e->u.call.name, e->u.call.args,
                               e->u.call.arg_count, &mr)) {
                int ext_rc = apply_external_inherited_lookup(
                    S, e, S->cls->name, S->cls->name, 0);
                if (ext_rc > 0) return e->ty;
                if (ext_rc < 0 || S->failed) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                fail_at(S, e->line, e->col, "unknown method call");
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (method_access_check(S, e, mr.owner->name, mr.method->access) != 0) {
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
            if (check_ast_method_throws(S, mr.method, e->line, e->col) != 0) {
                return ast_ty_builtin(AST_TY_VOID);
            }
            call_set_varargs_pack(S, e, mr.method);
            /* 无限定名调用的接收者是隐式 this，限定类型就是当前类型 */
            if (mr.method->is_static) {
                e->u.call.decl_owner = dup_text(mr.owner->name);
                e->u.call.invoke_kind = AST_CALL_STATIC;
                e->u.call.owner_iface = mr.owner->is_interface;
            } else if (mr.method->access == AST_ACCESS_PRIVATE) {
                e->u.call.decl_owner = dup_text(mr.owner->name);
                /* 接口里的私有实例方法：javac 发 invokeinterface（不用
                   invokespecial），因为它不是「继承来的父实现」，而是同一个
                   接口内部的成员；类的私有方法仍然是 invokespecial。 */
                if (mr.owner->is_interface) {
                    e->u.call.invoke_kind = AST_CALL_INTERFACE;
                    e->u.call.owner_iface = 1;
                } else {
                    e->u.call.invoke_kind = AST_CALL_SPECIAL;
                }
            } else {
                e->u.call.decl_owner = dup_text(S->cls ? S->cls->name
                                                       : mr.owner->name);
                e->u.call.invoke_kind = (S->cls && S->cls->is_interface)
                                            ? AST_CALL_INTERFACE
                                            : AST_CALL_VIRTUAL;
            }
            e->u.call.desc = build_ast_descriptor(S, mr.method);
            if (!e->u.call.decl_owner || !e->u.call.desc) {
                fail_at(S, e->line, e->col, "out of memory");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = mr.method->return_type;
            return e->ty;
        }
        case AST_EX_NEW_ARRAY: {
            if (!e->u.new_array.init) {
                AstTypeRef size_ty = type_of(S, e->u.new_array.size);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                if (size_ty.kind != AST_TY_INT) {
                    fail_at(S, e->line, e->col, "array size must be int");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (e->u.new_array.size2) {
                    AstTypeRef s2 = type_of(S, e->u.new_array.size2);
                    if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                    if (s2.kind != AST_TY_INT) {
                        fail_at(S, e->line, e->col, "array size must be int");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                }
                if (e->u.new_array.size3) {
                    AstTypeRef s3 = type_of(S, e->u.new_array.size3);
                    if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                    if (s3.kind != AST_TY_INT) {
                        fail_at(S, e->line, e->col, "array size must be int");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                }
            }
            int d = e->u.new_array.dims;
            switch (e->u.new_array.elem_type.kind) {
                case AST_TY_INT:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_INT_ARRAY3
                                                  : (d >= 2 ? AST_TY_INT_ARRAY2
                                                            : AST_TY_INT_ARRAY));
                    break;
                case AST_TY_LONG:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_LONG_ARRAY3
                                                  : (d >= 2 ? AST_TY_LONG_ARRAY2
                                                            : AST_TY_LONG_ARRAY));
                    break;
                case AST_TY_FLOAT:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_FLOAT_ARRAY3
                                                  : (d >= 2 ? AST_TY_FLOAT_ARRAY2
                                                            : AST_TY_FLOAT_ARRAY));
                    break;
                case AST_TY_DOUBLE:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_DOUBLE_ARRAY3
                                                  : (d >= 2 ? AST_TY_DOUBLE_ARRAY2
                                                            : AST_TY_DOUBLE_ARRAY));
                    break;
                case AST_TY_BYTE:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_BYTE_ARRAY3
                                                  : (d >= 2 ? AST_TY_BYTE_ARRAY2
                                                            : AST_TY_BYTE_ARRAY));
                    break;
                case AST_TY_CHAR:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_CHAR_ARRAY3
                                                  : (d >= 2 ? AST_TY_CHAR_ARRAY2
                                                            : AST_TY_CHAR_ARRAY));
                    break;
                case AST_TY_SHORT:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_SHORT_ARRAY3
                                                  : (d >= 2 ? AST_TY_SHORT_ARRAY2
                                                            : AST_TY_SHORT_ARRAY));
                    break;
                case AST_TY_STRING:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_STRING_ARRAY3
                                                  : (d >= 2 ? AST_TY_STRING_ARRAY2
                                                            : AST_TY_STRING_ARRAY));
                    break;
                case AST_TY_OBJECT: {
                    const char *comp = e->u.new_array.elem_type.cls;
                    if (!comp) comp = "java/lang/Object";
                    if (strcmp(comp, "java/lang/String") == 0)
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_STRING_ARRAY3
                                                      : (d >= 2 ? AST_TY_STRING_ARRAY2
                                                                : AST_TY_STRING_ARRAY));
                    else
                        e->ty = ast_ty_ref_array(comp, d >= 3 ? 3 : (d >= 2 ? 1 : 0));
                    break;
                }
                default:
                    fail_at(S, e->line, e->col, "unsupported array element type");
                    return ast_ty_builtin(AST_TY_VOID);
            }
            if (e->u.new_array.init) {
                if (type_array_init(S, e->u.new_array.init, e->ty).kind == AST_TY_VOID &&
                    S->failed)
                    return ast_ty_builtin(AST_TY_VOID);
            }
            return e->ty;
        }
        case AST_EX_ARRAY_INIT:
            fail_at(S, e->line, e->col,
                    "array initializer requires an array target type");
            return ast_ty_builtin(AST_TY_VOID);
        case AST_EX_ASSIGN: {
            AstExpr *lhs = e->u.assign.lhs;
            if (!lhs || (lhs->kind != AST_EX_NAME && lhs->kind != AST_EX_FIELD &&
                         lhs->kind != AST_EX_ARRAY_LOAD)) {
                fail_at(S, e->line, e->col, "invalid assignment target");
                return ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef lt = type_of(S, lhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            AstExpr **rhs = &e->u.assign.rhs;
            if (e->u.assign.compound) {
                AstTypeRef ct = ast_ty_builtin(AST_TY_VOID);
                if (prepare_compound_rhs(S, lt, rhs, e->u.assign.op,
                                         e->line, e->col, &ct) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
                e->u.assign.compound_type = ct;
            } else {
                AstTypeRef got = type_of_expected(S, *rhs, lt);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                if (!ty_assignable(S, lt, got)) {
                    fail_at(S, e->line, e->col, "assignment type mismatch");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (adapt_assignment_expr(S, rhs, lt, 0) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = lt;
            return e->ty;
        }
        case AST_EX_SWITCH: {
            AstStmt *sw = e->u.switch_expr.stmt;
            if (!sw || sw->kind != AST_ST_SWITCH) {
                fail_at(S, e->line, e->col, "invalid switch expression");
                return ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef st = type_of(S, sw->expr);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (!is_int_type(st)) {
                fail_at(S, sw->line, sw->col, "switch selector must be int");
                return ast_ty_builtin(AST_TY_VOID);
            }
            int seen[256];
            int seen_n = 0;
            for (int i = 0; i < sw->case_count; i++) {
                AstSwitchCase *c = &sw->cases[i];
                if (c->arrow && c->body.count == 1 &&
                    c->body.items[0].kind == AST_ST_EXPR) {
                    c->body.items[0].kind = AST_ST_YIELD;
                }
                if (c->is_default) continue;
                int nlab = c->label_count > 0 ? c->label_count : 1;
                free(c->label_values);
                c->label_values = NULL;
                if (nlab > 1) {
                    c->label_values = calloc((size_t)nlab, sizeof(int32_t));
                    if (!c->label_values) {
                        fail_at(S, sw->line, sw->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                }
                for (int k = 0; k < nlab; k++) {
                    AstExpr *label = (c->label_count > 0 && c->labels)
                                         ? c->labels[k] : c->label;
                    if (!label) continue;
                    type_of(S, label);
                    if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                    ConstValue cv;
                    if (!sema_const_value(S, label, &cv) || cv.kind != CONST_INT) {
                        fail_at(S, label->line, label->col,
                                "case label must be a constant int expression");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    for (int z = 0; z < seen_n; z++) {
                        if (seen[z] == cv.i) {
                            fail_at(S, label->line, label->col,
                                    "duplicate case label");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                    }
                    if (seen_n >= (int)(sizeof(seen) / sizeof(seen[0]))) {
                        fail_at(S, label->line, label->col,
                                "too many case labels in switch expression");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    seen[seen_n++] = cv.i;
                    if (c->label_values) c->label_values[k] = cv.i;
                    c->value = cv.i;
                }
            }
            AstTypeRef res = ast_ty_builtin(AST_TY_VOID);
            int has_yield = 0;
            for (int i = 0; i < sw->case_count; i++) {
                for (int j = 0; j < sw->cases[i].body.count; j++) {
                    if (scan_switch_yields(S, &sw->cases[i].body.items[j],
                                           &res, &has_yield) != 0)
                        return ast_ty_builtin(AST_TY_VOID);
                }
            }
            if (!has_yield || res.kind == AST_TY_VOID) {
                fail_at(S, e->line, e->col,
                        "switch expression has no yield value");
                return ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef saved_type = S->switch_yield_type;
            int saved_depth = S->switch_expr_depth;
            S->switch_yield_type = res;
            S->switch_expr_depth = saved_depth + 1;
            S->switch_depth++;
            for (int i = 0; i < sw->case_count; i++) {
                if (typecheck_block(S, &sw->cases[i].body, 1) != 0) {
                    S->switch_depth--;
                    S->switch_expr_depth = saved_depth;
                    S->switch_yield_type = saved_type;
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }
            S->switch_depth--;
            S->switch_expr_depth = saved_depth;
            S->switch_yield_type = saved_type;
            e->ty = res;
            return res;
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
        case AST_EX_NULL:
            e->ty = ast_ty_object(NULL);
            return e->ty;
        case AST_EX_CLASS_LIT:
            e->ty = ast_ty_object("java/lang/Class");
            return e->ty;
        case AST_EX_INSTANCEOF: {
            AstTypeRef ot = type_of(S, e->u.typeop.operand);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (!is_ref_type(ot) &&
                !(ot.kind == AST_TY_OBJECT && !ot.cls)) {
                fail_at(S, e->line, e->col,
                        "instanceof requires reference operand");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        }
        case AST_EX_CAST: {
            const char *tn = e->u.typeop.type_name;
            AstType target_kind;
            if (primitive_type_from_name(tn, &target_kind)) {
                AstExpr *operand = e->u.typeop.operand;
                AstTypeRef ot = type_of(S, operand);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);

                AstTypeRef dst_prim = ast_ty_builtin(target_kind);
                AstTypeRef src_unboxed = unboxed_type_ref(ot);
                if (target_kind == AST_TY_BOOL) {
                    if (ot.kind != AST_TY_BOOL &&
                        src_unboxed.kind != AST_TY_BOOL) {
                        fail_at(S, e->line, e->col,
                                "inconvertible types in primitive cast");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (src_unboxed.kind == AST_TY_BOOL &&
                        adapt_unbox_expr(S, &e->u.typeop.operand, dst_prim) != 0) {
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    e->ty = dst_prim;
                    return e->ty;
                }

                int tc = numeric_category(dst_prim);
                int oc = numeric_category(ot);
                int legacy_bool_to_int =
                    target_kind == AST_TY_INT && ot.kind == AST_TY_BOOL;
                if (tc < 0) {
                    fail_at(S, e->line, e->col, "inconvertible types in primitive cast");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (oc < 0 && numeric_category(src_unboxed) >= 0) {
                    /* 拆箱转换只能搭配宽化；窄化必须再写一层原始类型 cast，
                       例如 (byte)(int) integer。 */
                    if (!invocation_numeric_allowed(dst_prim, src_unboxed)) {
                        fail_at(S, e->line, e->col,
                                "inconvertible types in primitive cast");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (adapt_unbox_expr(S, &e->u.typeop.operand, dst_prim) != 0)
                        return ast_ty_builtin(AST_TY_VOID);
                } else if (oc < 0 && !legacy_bool_to_int) {
                    fail_at(S, e->line, e->col, "inconvertible types in primitive cast");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = dst_prim;
                return e->ty;
            }

            AstTypeRef target = ast_ty_from_binary(S, tn);
            AstExpr *operand = e->u.typeop.operand;
            AstTypeRef ot2 = type_of_expected(S, operand, target);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);

            if (!is_ref_type(ot2) &&
                !(ot2.kind == AST_TY_OBJECT && !ot2.cls)) {
                /* 装箱 cast 只做精确装箱，或装箱后向 Number/Serializable/Object
                   引用宽化；不能把 int 先宽化/窄化再直接装箱成 Long/Byte。
                   需要数值转换时由嵌套原始 cast 显式表达。 */
                const char *exact_wrapper = boxed_internal_name(ot2);
                AstTypeRef target_prim = unboxed_type_ref(target);
                int box_cast_allowed = 0;
                if (exact_wrapper && target.kind == AST_TY_OBJECT && target.cls) {
                    if (target_prim.kind != AST_TY_VOID) {
                        box_cast_allowed = ty_same(target_prim, ot2);
                    } else {
                        box_cast_allowed =
                            class_name_is_sub(S, exact_wrapper, target.cls);
                    }
                }

                if (box_cast_allowed) {
                    if (adapt_boxing_expr(S, &e->u.typeop.operand, target) != 0)
                        return ast_ty_builtin(AST_TY_VOID);
                    e->ty = target;
                    return e->ty;
                }

                fail_at(S, e->line, e->col, "inconvertible types in cast");
                return ast_ty_builtin(AST_TY_VOID);
            }

            if (target.kind == AST_TY_OBJECT && target.cls &&
                ot2.kind == AST_TY_OBJECT && ot2.cls &&
                !reference_cast_possible(S, ot2.cls, target.cls)) {
                fail_at(S, e->line, e->col, "inconvertible types in cast");
                return ast_ty_builtin(AST_TY_VOID);
            }

            e->ty = target;
            return e->ty;
        }
        case AST_EX_LAMBDA:
            fail_at(S, e->line, e->col,
                    "lambda expression needs a target functional interface");
            return ast_ty_builtin(AST_TY_VOID);
        case AST_EX_METHOD_REF:
            fail_at(S, e->line, e->col,
                    "method reference needs a target functional interface");
            return ast_ty_builtin(AST_TY_VOID);
        default:
            fail_at(S, e->line, e->col, "unsupported expression");
            return ast_ty_builtin(AST_TY_VOID);
    }
}

static int typecheck_stmt(Sema *S, AstStmt *s) {
    if (!s || S->failed) return S->failed ? -1 : 0;
    switch (s->kind) {
        case AST_ST_PRINT: {
            if (!s->expr) return 0; /* print()/println() 无参形式 */
            AstTypeRef t = type_of(S, s->expr);
            if (S->failed) return -1;
            if (t.kind != AST_TY_INT && t.kind != AST_TY_LONG &&
                t.kind != AST_TY_FLOAT && t.kind != AST_TY_DOUBLE &&
                t.kind != AST_TY_BYTE && t.kind != AST_TY_SHORT &&
                t.kind != AST_TY_BOOL && t.kind != AST_TY_CHAR &&
                t.kind != AST_TY_STRING && t.kind != AST_TY_OBJECT) {
                fail_at(S, s->line, s->col,
                        "println requires a numeric, boolean, char, String or object value");
                return -1;
            }
            return 0;
        }
        case AST_ST_RETURN: {
            AstTypeRef want = S->has_ret_override
                                  ? S->ret_override
                                  : (S->method ? S->method->return_type
                                               : ast_ty_builtin(AST_TY_VOID));
            if (!s->expr) {
                if (want.kind != AST_TY_VOID) {
                    fail_at(S, s->line, s->col, "return value required");
                    return -1;
                }
                return 0;
            }
            AstTypeRef got = type_of_expected(S, s->expr, want);
            if (S->failed) return -1;
            if (want.kind == AST_TY_VOID) {
                fail_at(S, s->line, s->col, "void method cannot return a value");
                return -1;
            }
            if (!ty_assignable(S, want, got)) {
                fail_at(S, s->line, s->col, "return type mismatch");
                return -1;
            }
            if (adapt_assignment_expr(S, &s->expr, want, 0) != 0)
                return -1;
            got = s->expr->ty;
            if (S->lambda_return_collect) {
                S->lambda_join_ret = S->lambda_has_return
                    ? join_lambda_return(S->lambda_join_ret, got)
                    : got;
                S->lambda_has_return = 1;
            }
            if (adapt_assignment_expr(S, &s->expr, want, 0) != 0) return -1;
            return 0;
        }
        case AST_ST_EXPR:
            type_of(S, s->expr);
            return S->failed ? -1 : 0;
        case AST_ST_DECL: {
            AstTypeRef got = type_of_expected(S, s->expr, s->type);
            if (S->failed) return -1;
            if (s->type.kind == AST_TY_VOID) {
                fail_at(S, s->line, s->col, "variable type cannot be void");
                return -1;
            }
            if (!ty_assignable(S, s->type, got)) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            if (s->is_compound) {
                if (prepare_compound_rhs(S, s->type, &s->expr,
                                         s->compound_op, s->line, s->col,
                                         &s->compound_type) != 0) return -1;
            } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
                return -1;
            }
            if (locals_add(S, s->name, s->type, s->line, s->col) < 0) return -1;
            {
                int didx = locals_find(&S->locals, s->name);
                if (didx >= 0) {
                    ConstKind stored = CONST_NONE;
                    if (is_integral_type(s->type)) stored = CONST_INT;
                    else if (is_long_type(s->type)) stored = CONST_LONG;
                    else if (s->type.kind == AST_TY_BOOL) stored = CONST_BOOL;

                    S->locals.finals[didx] = s->is_final ? 1 : 0;
                    if (s->is_final && s->expr && stored != CONST_NONE) {
                        ConstValue cv;
                        int ok = sema_const_value(S, s->expr, &cv);
                        if (ok && stored == CONST_LONG) {
                            int64_t l;
                            ok = const_to_long(&cv, &l);
                            if (ok) { cv.kind = CONST_LONG; cv.l = l; }
                        } else if (ok && cv.kind != stored) {
                            ok = 0;
                        }
                        if (ok) {
                            S->locals.const_kind[didx] = cv.kind;
                            S->locals.const_values[didx] = cv.i;
                            S->locals.const_long_values[didx] = cv.l;
                        }
                    }
                }
            }
            return 0;
        }
        case AST_ST_ASSIGN: {
            if (s->name_is_field == 0) {
                int idx = locals_find(&S->locals, s->name);
                if (idx < 0) {
                    fail_at(S, s->line, s->col, "assignment to undeclared variable");
                    return -1;
                }
                if (S->locals.finals[idx]) {
                    fail_at(S, s->line, s->col,
                            "cannot assign a value to final variable");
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
                if (check_final_field_write(S, s->line, s->col, &fr) != 0) return -1;
                s->type = fr.field->type;
            }
            AstTypeRef got = type_of_expected(S, s->expr, s->type);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, got)) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            if (s->is_compound) {
                if (prepare_compound_rhs(S, s->type, &s->expr,
                                         s->compound_op, s->line, s->col,
                                         &s->compound_type) != 0) return -1;
            } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
                return -1;
            }
            return 0;
        }
        case AST_ST_FIELD_STORE: {
            if (s->name_is_field == 1) {
                /* 静态字段写入：resolve 期已解析出声明类 */
                if (s->field_owner && class_index(S, s->field_owner) < 0) {
                    ExternalFieldHit fh;
                    if (resolve_external_field(S, s->field_owner, s->name, &fh) != 0 ||
                        !fh.is_static) {
                        external_field_hit_free(&fh);
                        fail_at(S, s->line, s->col, "unknown static field");
                        return -1;
                    }
                    int wildcard_write_denied = 0;
                    s->type = ext_generic_field_type_ex(
                        S, s->field_owner, NULL, &fh, 1,
                        &wildcard_write_denied);
                    free(s->field_desc);
                    s->field_desc = dup_text(fh.desc);
                    if (fh.is_final) {
                        external_field_hit_free(&fh);
                        fail_at(S, s->line, s->col,
                                "cannot assign a value to final variable");
                        return -1;
                    }
                    external_field_hit_free(&fh);
                    AstTypeRef got = s->is_compound
                                         ? type_of(S, s->expr)
                                         : type_of_expected(S, s->expr, s->type);
                    if (S->failed) return -1;
                    if (wildcard_write_denied &&
                        s->expr->kind != AST_EX_NULL) {
                        fail_at(S, s->line, s->col,
                                "cannot assign to field of wildcard-parameterized type");
                        return -1;
                    }
                    if (!ty_assignable(S, s->type, got)) {
                        fail_at(S, s->line, s->col, "assignment type mismatch");
                        return -1;
                    }
                    if (s->is_compound) {
                        if (prepare_compound_rhs(S, s->type, &s->expr,
                                                 s->compound_op, s->line, s->col,
                                                 &s->compound_type) != 0) return -1;
                    } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
                        return -1;
                    }
                    return 0;
                }
                FieldRef sfr;
                if (!field_lookup(S, s->field_owner, s->name, &sfr) ||
                    !sfr.field->is_static) {
                    fail_at(S, s->line, s->col, "unknown static field");
                    return -1;
                }
                s->type = sfr.field->type;
                if (check_final_field_write(S, s->line, s->col, &sfr) != 0) return -1;
                AstTypeRef got = s->is_compound
                                     ? type_of(S, s->expr)
                                     : type_of_expected(S, s->expr, s->type);
                if (S->failed) return -1;
                if (!ty_assignable(S, s->type, got)) {
                    fail_at(S, s->line, s->col, "assignment type mismatch");
                    return -1;
                }
                if (s->is_compound) {
                if (prepare_compound_rhs(S, s->type, &s->expr,
                                         s->compound_op, s->line, s->col,
                                         &s->compound_type) != 0) return -1;
            } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
                return -1;
            }
                return 0;
            }
            AstTypeRef ot = type_of(S, s->object);
            if (S->failed) return -1;
            if (ot.kind == AST_TY_OBJECT && ot.cls &&
                class_index(S, ot.cls) < 0) {
                ExternalFieldHit fh;
                if (resolve_external_field(S, ot.cls, s->name, &fh) != 0) {
                    fail_at(S, s->line, s->col, "unknown instance field");
                    return -1;
                }
                if (fh.is_static) {
                    external_field_hit_free(&fh);
                    fail_at(S, s->line, s->col,
                            "static field accessed through instance");
                    return -1;
                }
                if (fh.is_final) {
                    external_field_hit_free(&fh);
                    fail_at(S, s->line, s->col,
                            "cannot assign a value to final variable");
                    return -1;
                }
                int wildcard_write_denied = 0;
                s->type = ext_generic_field_type_ex(
                    S, ot.cls, ot.sig, &fh, 1, &wildcard_write_denied);
                free(s->field_owner);
                free(s->field_desc);
                s->field_owner = dup_text(fh.decl_owner);
                s->field_desc = dup_text(fh.desc);
                external_field_hit_free(&fh);
                if (!s->field_owner) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                AstTypeRef got = s->is_compound
                                     ? type_of(S, s->expr)
                                     : type_of_expected(S, s->expr, s->type);
                if (S->failed) return -1;
                if (wildcard_write_denied &&
                    s->expr->kind != AST_EX_NULL) {
                    fail_at(S, s->line, s->col,
                            "cannot assign to field of wildcard-parameterized type");
                    return -1;
                }
                if (!ty_assignable(S, s->type, got)) {
                    fail_at(S, s->line, s->col, "assignment type mismatch");
                    return -1;
                }
                if (s->is_compound) {
                    if (prepare_compound_rhs(S, s->type, &s->expr,
                                             s->compound_op, s->line, s->col,
                                             &s->compound_type) != 0) return -1;
                } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
                    return -1;
                }
                return 0;
            }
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
            if (check_final_field_write(S, s->line, s->col, &fr) != 0) return -1;
            AstTypeRef got = s->is_compound
                                 ? type_of(S, s->expr)
                                 : type_of_expected(S, s->expr, s->type);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, got)) {
                fail_at(S, s->line, s->col, "assignment type mismatch");
                return -1;
            }
            if (s->is_compound) {
                if (prepare_compound_rhs(S, s->type, &s->expr,
                                         s->compound_op, s->line, s->col,
                                         &s->compound_type) != 0) return -1;
            } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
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
            if (s->index2) {
                if (!ast_ty_is_array(s->type)) {
                    fail_at(S, s->line, s->col, "too many array dimensions in assignment");
                    return -1;
                }
                s->type = ast_ty_element(s->type);
            }
            if (s->index3) {
                if (!ast_ty_is_array(s->type)) {
                    fail_at(S, s->line, s->col, "too many array dimensions in assignment");
                    return -1;
                }
                s->type = ast_ty_element(s->type);
            }
            AstTypeRef index_t = type_of(S, s->index);
            if (S->failed) return -1;
            if (index_t.kind != AST_TY_INT) {
                fail_at(S, s->line, s->col, "array index must be int");
                return -1;
            }
            if (s->index2) {
                AstTypeRef i2 = type_of(S, s->index2);
                if (S->failed) return -1;
                if (i2.kind != AST_TY_INT) {
                    fail_at(S, s->line, s->col, "array index must be int");
                    return -1;
                }
            }
            if (s->index3) {
                AstTypeRef i3 = type_of(S, s->index3);
                if (S->failed) return -1;
                if (i3.kind != AST_TY_INT) {
                    fail_at(S, s->line, s->col, "array index must be int");
                    return -1;
                }
            }
            AstTypeRef val = s->is_compound
                                 ? type_of(S, s->expr)
                                 : type_of_expected(S, s->expr, s->type);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, val)) {
                fail_at(S, s->line, s->col, "array element type mismatch");
                return -1;
            }
            if (s->is_compound) {
                if (prepare_compound_rhs(S, s->type, &s->expr,
                                         s->compound_op, s->line, s->col,
                                         &s->compound_type) != 0) return -1;
            } else if (adapt_assignment_expr(S, &s->expr, s->type, 0) != 0) {
                return -1;
            }
            return 0;
        }
        case AST_ST_CTOR_CALL: {
            if (!S->method || !S->method->is_ctor) {
                fail_at(S, s->line, s->col,
                        s->is_super
                            ? "call to super must be first statement in constructor"
                            : "call to this must be first statement in constructor");
                return -1;
            }
            if (prepare_call_arg_types(S, s->args, s->arg_count) != 0)
                return -1;
            free(s->ctor_owner);
            free(s->ctor_desc);
            s->ctor_owner = NULL;
            s->ctor_desc = NULL;
            s->ctor_varargs_pack_from = -1;
            s->ctor_varargs_elem = ast_ty_builtin(AST_TY_VOID);

            /* this(...) 转发到本类，super(...) 转发到直接父类（JVMS 4.10.1.9） */
            const char *target = s->is_super
                                     ? (S->cls->super_name ? S->cls->super_name
                                                           : "java/lang/Object")
                                     : S->cls->name;
            if (strcmp(target, "java/lang/Object") == 0) {
                if (s->arg_count != 0) {
                    fail_at(S, s->line, s->col,
                            "no suitable constructor in 'java/lang/Object'");
                    return -1;
                }
                s->ctor_owner = dup_text(target);
                s->ctor_desc = dup_text("()V");
                if (!s->ctor_owner || !s->ctor_desc) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                return 0;
            }
            if (class_index(S, target) < 0) {
                /* classpath 上的父类：构造器描述符来自真实类文件 */
                char *desc = NULL;
                int pack_from = -1;
                AstTypeRef pack_elem;
                if (check_external_ctor_call(S, target, s->args, s->arg_count,
                                             s->line, s->col, 0, &desc,
                                             &pack_from, &pack_elem) != 0) {
                    return -1;
                }
                s->ctor_owner = dup_text(target);
                if (!s->ctor_owner) {
                    free(desc);
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                s->ctor_desc = desc;
                s->ctor_varargs_pack_from = pack_from;
                s->ctor_varargs_elem = pack_elem;
                return 0;
            }
            MethodRef mr;
            if (!ctor_lookup(S, target, s->args, s->arg_count, &mr)) {
                char msg[192];
                snprintf(msg, sizeof(msg), "no suitable constructor in '%s'", target);
                fail_at(S, s->line, s->col, msg);
                return -1;
            }
            if (mr.method == S->method) {
                fail_at(S, s->line, s->col, "recursive constructor invocation");
                return -1;
            }
            if (access_check(S, mr.method->access, mr.owner->name, target,
                             s->line, s->col) != 0) {
                return -1;
            }
            if (check_args_against(S, s->args, s->arg_count, mr.method,
                                   s->line, s->col) != 0) {
                return -1;
            }
            if (check_ast_method_throws(S, mr.method, s->line, s->col) != 0) {
                return -1;
            }
            s->ctor_varargs_pack_from = varargs_pack_start(
                S, mr.method, s->args, s->arg_count, &s->ctor_varargs_elem);
            s->ctor_owner = dup_text(mr.owner->name);
            s->ctor_desc = build_ast_descriptor(S, mr.method);
            if (!s->ctor_owner || !s->ctor_desc) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            return 0;
        }
        case AST_ST_BREAK:
            return check_break_continue(S, s, 0);
        case AST_ST_CONTINUE:
            return check_break_continue(S, s, 1);
        case AST_ST_LABEL: {
            if (!s->labeled_stmt) {
                fail_at(S, s->line, s->col, "missing labeled statement");
                return -1;
            }
            if (control_label_push(S, s->label, stmt_is_loop_target(s->labeled_stmt),
                                   s->line, s->col) != 0) return -1;
            int rc = typecheck_stmt(S, s->labeled_stmt);
            control_label_pop(S);
            return rc;
        }
        case AST_ST_YIELD: {
            if (S->switch_expr_depth <= 0) {
                fail_at(S, s->line, s->col, "yield outside switch expression");
                return -1;
            }
            AstTypeRef want = S->switch_yield_type;
            AstTypeRef got = type_of_expected(S, s->expr, want);
            if (S->failed) return -1;
            if (!ty_assignable(S, want, got)) {
                fail_at(S, s->line, s->col, "yield value type mismatch");
                return -1;
            }
            if (adapt_assignment_expr(S, &s->expr, want, 0) != 0) return -1;
            return 0;
        }
        case AST_ST_FOREACH: {
            AstTypeRef arr = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!ast_ty_is_array(arr)) {
                fail_at(S, s->line, s->col,
                        "for-each currently supports array expressions only");
                return -1;
            }
            AstTypeRef elem = ast_ty_element(arr);
            if (!ty_same(s->type, elem)) {
                fail_at(S, s->line, s->col,
                        "for-each variable type must match array element type");
                return -1;
            }
            if (scope_push(S, S->locals.count) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (locals_add(S, s->name, s->type, s->line, s->col) < 0) {
                scope_pop(S);
                return -1;
            }
            S->loop_depth++;
            int rc = typecheck_block(S, &s->then_block, 1);
            S->loop_depth--;
            scope_pop(S);
            return rc;
        }
        case AST_ST_LOCAL_CLASS:
            /* 类体已由 parser 提升为独立 AstClass 并进入编译单元类表，
               这里只是声明位置的占位语句，运行期无动作。 */
            return 0;
        case AST_ST_SWITCH: {
            AstTypeRef st = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!is_int_type(st)) {
                fail_at(S, s->line, s->col, "switch selector must be int or boolean");
                return -1;
            }
            for (int i = 0; i < s->case_count; i++) {
                if (s->cases[i].is_default) continue;
                AstExpr *label = s->cases[i].label;
                type_of(S, label);
                if (S->failed) return -1;
                ConstValue cv;
                if (!sema_const_value(S, label, &cv) || cv.kind != CONST_INT) {
                    fail_at(S, label->line, label->col,
                            "case label must be a constant int or char expression");
                    return -1;
                }
                s->cases[i].value = cv.i;
            }
            for (int i = 0; i < s->case_count; i++) {
                if (!s->cases[i].is_default) {
                    for (int j = i + 1; j < s->case_count; j++) {
                        if (!s->cases[j].is_default &&
                            s->cases[j].value == s->cases[i].value) {
                            fail_at(S, s->cases[j].line, s->cases[j].col,
                                    "duplicate case label");
                            return -1;
                        }
                    }
                }
            }
            S->switch_depth++;
            for (int i = 0; i < s->case_count; i++) {
                if (typecheck_block(S, &s->cases[i].body, 1) != 0) {
                    S->switch_depth--;
                    return -1;
                }
            }
            S->switch_depth--;
            return 0;
        }
        case AST_ST_THROW: {
            AstTypeRef t = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!is_ref_type(t)) {
                fail_at(S, s->line, s->col, "throw expression must be a reference type");
                return -1;
            }
            if (!type_is_throwable(S, t)) {
                fail_at(S, s->line, s->col, "throw expression must be a Throwable subtype");
                return -1;
            }
            if (check_checked_exception_type(S, t, s->line, s->col) != 0) return -1;
            return 0;
        }
        case AST_ST_SYNC: {
            AstTypeRef t = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!is_ref_type(t) && !(t.kind == AST_TY_OBJECT && !t.cls)) {
                fail_at(S, s->line, s->col, "synchronized requires a reference");
                return -1;
            }
            if (typecheck_block(S, &s->then_block, 1) != 0) return -1;
            /* 脱糖为 try/finally：禁止 return/break 穿过（与 finally 永久简化一致） */
            if (forbid_ret_break_block(S, &s->then_block) != 0) return -1;
            return 0;
        }
        case AST_ST_TRY: {
            int has_res = s->resource_count > 0;
            if (S->try_depth >= (int)(sizeof(S->try_ctx) / sizeof(S->try_ctx[0]))) {
                fail_at(S, s->line, s->col, "try nesting too deep");
                return -1;
            }
            S->try_ctx[S->try_depth].catches = s->catches;
            S->try_ctx[S->try_depth].count = s->catch_count;
            S->try_depth++;
            if (has_res && scope_push(S, S->locals.count) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                S->try_depth--;
                return -1;
            }
            if (has_res) {
                for (int i = 0; i < s->resource_count; i++) {
                    AstResource *r = &s->resources[i];
                    AstTypeRef rt;
                    if (r->is_var_ref) {
                        int idx = locals_find(&S->locals, r->var_name);
                        if (idx < 0) {
                            fail_at(S, r->line, r->col, "undefined resource variable");
                            S->try_depth--;
                            if (has_res) scope_pop(S);
                            return -1;
                        }
                        rt = S->locals.types[idx];
                        r->type = rt;
                    } else {
                        rt = r->type;
                        AstTypeRef got = type_of_expected(S, r->init, rt);
                        if (S->failed) {
                            S->try_depth--;
                            if (has_res) scope_pop(S);
                            return -1;
                        }
                        if (!ty_assignable(S, rt, got)) {
                            fail_at(S, r->line, r->col, "assignment type mismatch");
                            S->try_depth--;
                            if (has_res) scope_pop(S);
                            return -1;
                        }
                        if (adapt_assignment_expr(S, &r->init, rt, 0) != 0) {
                            S->try_depth--;
                            if (has_res) scope_pop(S);
                            return -1;
                        }
                        if (locals_add(S, r->var_name, rt, r->line, r->col) < 0) {
                            S->try_depth--;
                            if (has_res) scope_pop(S);
                            return -1;
                        }
                        S->locals.finals[S->locals.count - 1] = 1;
                    }
                    if (!type_is_autocloseable(S, rt)) {
                        fail_at(S, r->line, r->col,
                                "resource type does not implement AutoCloseable");
                        S->try_depth--;
                        if (has_res) scope_pop(S);
                        return -1;
                    }
                    if (check_resource_close_throws(S, rt, r->line, r->col) != 0) {
                        S->try_depth--;
                        if (has_res) scope_pop(S);
                        return -1;
                    }
                }
            }
            int trc = typecheck_block(S, &s->try_block, 1);
            S->try_depth--;
            if (trc != 0) {
                if (has_res) scope_pop(S);
                return trc;
            }
            if (has_res) scope_pop(S);
            for (int i = 0; i < s->catch_count; i++) {
                AstCatch *c = &s->catches[i];
                if (validate_catch_types(S, c) != 0) return -1;
                AstTypeRef ety = catch_common_type(S, c);
                if (scope_push(S, S->locals.count) != 0) {
                    fail_at(S, c->line, c->col, "out of memory");
                    return -1;
                }
                if (locals_add(S, c->var_name, ety, c->line, c->col) < 0) {
                    scope_pop(S);
                    return -1;
                }
                if (typecheck_block(S, &c->body, 0) != 0) {
                    scope_pop(S);
                    return -1;
                }
                scope_pop(S);
            }
            if (s->has_finally && typecheck_block(S, &s->finally_block, 1) != 0) return -1;
            if (s->has_finally) {
                if (forbid_ret_break_block(S, &s->try_block) != 0) return -1;
                for (int i = 0; i < s->catch_count; i++) {
                    if (forbid_ret_break_block(S, &s->catches[i].body) != 0) return -1;
                }
                if (forbid_ret_break_block(S, &s->finally_block) != 0) return -1;
            }
            return 0;
        }
        case AST_ST_IF: {
            type_of(S, s->expr);
            if (S->failed) return -1;
            int tc_mark = S->locals.count;
            if (scope_push(S, tc_mark) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (declare_true_patterns(S, s->expr) != 0 ||
                typecheck_block(S, &s->then_block, 1) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            if (s->else_block.count > 0) {
                if (scope_push(S, tc_mark) != 0) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                if (declare_false_patterns(S, s->expr) != 0 ||
                    typecheck_block(S, &s->else_block, 1) != 0) {
                    scope_pop(S);
                    return -1;
                }
                scope_pop(S);
            }
            return 0;
        }
        case AST_ST_WHILE: {
            type_of(S, s->expr);
            if (S->failed) return -1;
            S->loop_depth++;
            int rc = typecheck_block(S, &s->then_block, 1);
            S->loop_depth--;
            return rc;
        }
        case AST_ST_DO: {
            S->loop_depth++;
            if (typecheck_block(S, &s->then_block, 1) != 0) {
                S->loop_depth--;
                return -1;
            }
            S->loop_depth--;
            type_of(S, s->expr);
            return S->failed ? -1 : 0;
        }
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
            S->loop_depth++;
            if (typecheck_block(S, &s->for_body, 1) != 0) {
                S->loop_depth--;
                scope_pop(S);
                return -1;
            }
            S->loop_depth--;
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
    S->loop_depth = 0;
    S->switch_depth = 0;
    S->label_count = 0;
    S->try_depth = 0;
    S->final_written_count = 0;
    for (int i = 0; i < m->throws_count; i++) {
        const char *tn = m->throws_names[i];
        if (!tn) continue;
        if (!type_is_throwable(S, ast_ty_object(tn))) {
            fail_at(S, m->line, m->col, "throws type must be a Throwable subtype");
            return -1;
        }
    }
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
        S->in_instance_field_init = !f->is_static;
        AstTypeRef got = type_of_expected(S, f->init, f->type);
        S->in_instance_field_init = 0;
        if (S->failed) return -1;
        if (!ty_assignable(S, f->type, got)) {
            fail_at(S, f->line, f->col, "field initializer type mismatch");
            return -1;
        }
        if (adapt_assignment_expr(S, &f->init, f->type, 0) != 0) return -1;
    }
    for (int i = 0; i < cl->method_count; i++) {
        if (typecheck_method(S, &cl->methods[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- finally 区域禁止 return/break（范围 A） ---------- */

static int forbid_ret_break_block(Sema *S, const AstBlock *b);

static int forbid_ret_break_stmt(Sema *S, const AstStmt *s) {
    if (!s) return 0;
    switch (s->kind) {
        case AST_ST_RETURN:
            fail_at(S, s->line, s->col, "return not allowed in try/catch/finally");
            return -1;
        case AST_ST_BREAK:
            fail_at(S, s->line, s->col, "break not allowed in try/catch/finally");
            return -1;
        case AST_ST_CONTINUE:
            fail_at(S, s->line, s->col, "continue not allowed in try/catch/finally");
            return -1;
        case AST_ST_LABEL:
            return forbid_ret_break_stmt(S, s->labeled_stmt);
        case AST_ST_IF:
            if (forbid_ret_break_block(S, &s->then_block) != 0) return -1;
            return forbid_ret_break_block(S, &s->else_block);
        case AST_ST_WHILE:
        case AST_ST_DO:
        case AST_ST_BLOCK:
        case AST_ST_SYNC:
            return forbid_ret_break_block(S, &s->then_block);
        case AST_ST_FOR:
            if (s->for_init && forbid_ret_break_stmt(S, s->for_init) != 0) return -1;
            if (s->for_update && forbid_ret_break_stmt(S, s->for_update) != 0) return -1;
            return forbid_ret_break_block(S, &s->for_body);
        case AST_ST_SWITCH:
            for (int i = 0; i < s->case_count; i++) {
                if (forbid_ret_break_block(S, &s->cases[i].body) != 0) return -1;
            }
            return 0;
        case AST_ST_TRY:
            if (forbid_ret_break_block(S, &s->try_block) != 0) return -1;
            for (int i = 0; i < s->catch_count; i++) {
                if (forbid_ret_break_block(S, &s->catches[i].body) != 0) return -1;
            }
            if (s->has_finally && forbid_ret_break_block(S, &s->finally_block) != 0) return -1;
            return 0;
        default:
            return 0;
    }
}

static int forbid_ret_break_block(Sema *S, const AstBlock *b) {
    if (!b) return 0;
    for (int i = 0; i < b->count; i++) {
        if (forbid_ret_break_stmt(S, &b->items[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- Returns ---------- */

static int stmt_always_returns(const AstStmt *s);
static int block_always_returns(const AstBlock *b);

static int block_always_returns(const AstBlock *b) {
    for (int i = 0; i < b->count; i++) {
        if (stmt_always_returns(&b->items[i])) return 1;
        if (b->items[i].kind == AST_ST_BREAK ||
            b->items[i].kind == AST_ST_CONTINUE) {
            return 0;  /* 后续语句不可达，且该块不以 return 结束 */
        }
    }
    return 0;
}

static int block_has_break(const AstBlock *b);

static int stmt_has_break(const AstStmt *s) {
    if (!s) return 0;
    switch (s->kind) {
        case AST_ST_BREAK:
            return 1;
        case AST_ST_IF:
            return block_has_break(&s->then_block) || block_has_break(&s->else_block);
        case AST_ST_WHILE:
        case AST_ST_DO:
        case AST_ST_BLOCK:
        case AST_ST_SYNC:
            return block_has_break(&s->then_block);
        case AST_ST_LABEL:
            return stmt_has_break(s->labeled_stmt);
        case AST_ST_FOR:
            return (s->for_init && stmt_has_break(s->for_init)) ||
                   (s->for_update && stmt_has_break(s->for_update)) ||
                   block_has_break(&s->for_body);
        case AST_ST_SWITCH:
            for (int i = 0; i < s->case_count; i++) {
                if (block_has_break(&s->cases[i].body)) return 1;
            }
            return 0;
        case AST_ST_TRY:
            if (block_has_break(&s->try_block)) return 1;
            for (int i = 0; i < s->catch_count; i++) {
                if (block_has_break(&s->catches[i].body)) return 1;
            }
            return s->has_finally && block_has_break(&s->finally_block);
        default:
            return 0;
    }
}

static int block_has_break(const AstBlock *b) {
    for (int i = 0; i < b->count; i++) {
        if (stmt_has_break(&b->items[i])) return 1;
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
            /* 字面 true 且循环体内没有可退出该循环的 break 时不会走到块末尾。 */
            if (s->expr && s->expr->kind == AST_EX_BOOL && s->expr->u.int_value == 1)
                return !block_has_break(&s->then_block);
            return 0;
        case AST_ST_DO:
            if (block_always_returns(&s->then_block)) return 1;
            if (s->expr && s->expr->kind == AST_EX_BOOL && s->expr->u.int_value == 1)
                return !block_has_break(&s->then_block);
            return 0;
        case AST_ST_FOR:
            if (block_always_returns(&s->for_body)) return 1;
            /* for 降糖后若 cond 恒真则等同 while(true)；缺省 cond 视为恒真 */
            if (!s->for_cond ||
                (s->for_cond->kind == AST_EX_BOOL && s->for_cond->u.int_value == 1))
                return !block_has_break(&s->for_body);
            return 0;
        case AST_ST_LABEL:
            return s->labeled_stmt && stmt_always_returns(s->labeled_stmt);
        case AST_ST_SWITCH: {
            int has_default = 0;
            for (int i = 0; i < s->case_count; i++) {
                if (s->cases[i].is_default) has_default = 1;
            }
            if (!has_default) return 0;
            for (int i = 0; i < s->case_count; i++) {
                if (!block_always_returns(&s->cases[i].body)) return 0;
            }
            return 1;
        }
        case AST_ST_BREAK:
        case AST_ST_CONTINUE:
            return 0;
        case AST_ST_THROW:
            return 1;
        case AST_ST_TRY: {
            int try_or_catch_abrupt = block_always_returns(&s->try_block);
            if (try_or_catch_abrupt) {
                for (int i = 0; i < s->catch_count; i++) {
                    if (!block_always_returns(&s->catches[i].body)) {
                        try_or_catch_abrupt = 0;
                        break;
                    }
                }
            }
            if (s->has_finally) {
                if (try_or_catch_abrupt) return 1;
                return block_always_returns(&s->finally_block);
            }
            return try_or_catch_abrupt;
        }
        default:
            return 0;
    }
}

static int pass_returns(Sema *S, AstClass *cl) {
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (m->is_abstract || m->is_native) continue;   /* 抽象/native 方法没有方法体 */
        if (m->return_type.kind == AST_TY_VOID) continue;
        if (!block_always_returns(&m->body)) {
            fail_at(S, m->line, m->col, "missing return statement");
            return -1;
        }
    }
    return 0;
}

typedef struct {
    char name[64];
    const char *erasure;
} SemTypeVar;

static int sema_is_ident_char(unsigned char c, int first) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           c == '_' || c == '$' || (!first && c >= '0' && c <= '9');
}

/* 从 P1 保留的类型参数源码摘要（如 "< K , V extends Number >"）中提取
   类型变量名及擦除上界，用于声明侧泛型的擦除语义。 */
static int sema_parse_type_vars(Sema *S, const char *text, SemTypeVar *out,
                                int max) {
    int n = 0;
    if (!text) return 0;
    const char *p = strchr(text, '<');
    if (!p) return 0;
    p++;
    while (*p && *p != '>' && n < max) {
        while (*p == ' ' || *p == ',' || *p == '\t') p++;
        if (*p == '>' || !*p) break;
        int k = 0;
        while (*p && sema_is_ident_char((unsigned char)*p, k == 0)) {
            if (k < (int)sizeof(out[n].name) - 1) out[n].name[k] = *p;
            k++;
            p++;
        }
        if (k == 0) { p++; continue; }
        if (k >= (int)sizeof(out[n].name)) k = (int)sizeof(out[n].name) - 1;
        out[n].name[k] = 0;
        out[n].erasure = "java/lang/Object";
        int depth = 0;
        const char *q = p;
        while (*q && !(depth == 0 && (*q == ',' || *q == '>'))) {
            if (*q == '<') depth++;
            else if (*q == '>' && depth > 0) depth--;
            else if (depth == 0 &&
                     (q == p || q[-1] == ' ' || q[-1] == '\t') &&
                     strncmp(q, "extends", 7) == 0 &&
                     !sema_is_ident_char((unsigned char)q[7], 1)) {
                q += 7;
                while (*q == ' ' || *q == '\t') q++;
                char b[128];
                int bk = 0;
                while (*q && *q != ' ' && *q != '\t' && *q != ',' &&
                       *q != '<' && *q != '>') {
                    if (bk < (int)sizeof(b) - 1)
                        b[bk++] = (*q == '.') ? '/' : *q;
                    q++;
                }
                b[bk] = 0;
                if (bk > 0) {
                    int ci = class_index(S, b);
                    if (ci >= 0) {
                        out[n].erasure = S->classes[ci].decl->name;
                    } else if (cp_has_class(S->classpath, b)) {
                        out[n].erasure = sema_intern(S, b);
                    } else {
                        char jb[160];
                        snprintf(jb, sizeof(jb), "java/lang/%s", b);
                        if (cp_has_class(S->classpath, jb))
                            out[n].erasure = sema_intern(S, jb);
                    }
                }
                continue;
            }
            q++;
        }
        n++;
        p = q;
        if (*p == ',') p++;
    }
    return n;
}

static int sema_type_var_erasure(const SemTypeVar *vars, int n,
                                 const char *name, const char **out) {
    if (!name) return 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(vars[i].name, name) == 0) {
            *out = vars[i].erasure;
            return 1;
        }
    }
    return 0;
}

static void norm_ast_type(Sema *S, AstTypeRef *t, const SemTypeVar *vars,
                          int n) {
    (void)S;
    if (!t || !t->cls) return;
    const char *er = NULL;
    if (sema_type_var_erasure(vars, n, t->cls, &er)) t->cls = er;
}

static void norm_ast_block(Sema *S, AstBlock *b, const SemTypeVar *vars, int n);
static void norm_ast_stmt(Sema *S, AstStmt *s, const SemTypeVar *vars, int n);

static void norm_ast_expr(Sema *S, AstExpr *e, const SemTypeVar *vars, int n) {
    if (!e) return;
    switch (e->kind) {
        case AST_EX_BIN:
            norm_ast_expr(S, e->u.bin.lhs, vars, n);
            norm_ast_expr(S, e->u.bin.rhs, vars, n);
            break;
        case AST_EX_CMP:
            norm_ast_expr(S, e->u.cmp.lhs, vars, n);
            norm_ast_expr(S, e->u.cmp.rhs, vars, n);
            break;
        case AST_EX_LOGIC:
            norm_ast_expr(S, e->u.logic.lhs, vars, n);
            norm_ast_expr(S, e->u.logic.rhs, vars, n);
            break;
        case AST_EX_COND:
            norm_ast_expr(S, e->u.cond.cond, vars, n);
            norm_ast_expr(S, e->u.cond.then_expr, vars, n);
            norm_ast_expr(S, e->u.cond.else_expr, vars, n);
            break;
        case AST_EX_INCDEC:
            norm_ast_expr(S, e->u.incdec.operand, vars, n);
            break;
        case AST_EX_NEG:
        case AST_EX_BITNOT:
        case AST_EX_NOT:
        case AST_EX_ARRAY_LENGTH:
            norm_ast_expr(S, e->u.operand, vars, n);
            break;
        case AST_EX_CALL:
            norm_ast_expr(S, e->u.call.receiver, vars, n);
            for (int i = 0; i < e->u.call.arg_count; i++)
                norm_ast_expr(S, e->u.call.args[i], vars, n);
            norm_ast_type(S, &e->u.call.varargs_elem, vars, n);
            break;
        case AST_EX_FIELD:
            norm_ast_expr(S, e->u.field.object, vars, n);
            break;
        case AST_EX_NEW_OBJECT:
            norm_ast_expr(S, e->u.new_object.qualifier, vars, n);
            for (int i = 0; i < e->u.new_object.arg_count; i++)
                norm_ast_expr(S, e->u.new_object.args[i], vars, n);
            norm_ast_type(S, &e->u.new_object.varargs_elem, vars, n);
            break;
        case AST_EX_NEW_ARRAY:
            norm_ast_type(S, &e->u.new_array.elem_type, vars, n);
            norm_ast_expr(S, e->u.new_array.size, vars, n);
            norm_ast_expr(S, e->u.new_array.size2, vars, n);
            norm_ast_expr(S, e->u.new_array.size3, vars, n);
            norm_ast_expr(S, e->u.new_array.init, vars, n);
            break;
        case AST_EX_ARRAY_LOAD:
            norm_ast_expr(S, e->u.at.array, vars, n);
            norm_ast_expr(S, e->u.at.index, vars, n);
            break;
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST: {
            norm_ast_expr(S, e->u.typeop.operand, vars, n);
            const char *er = NULL;
            if (e->u.typeop.type_name &&
                sema_type_var_erasure(vars, n, e->u.typeop.type_name, &er)) {
                char *nw = dup_text(er);
                if (nw) {
                    free(e->u.typeop.type_name);
                    e->u.typeop.type_name = nw;
                }
            }
            break;
        }
        case AST_EX_LAMBDA:
            for (int i = 0; i < e->u.lambda.param_count; i++)
                norm_ast_type(S, &e->u.lambda.param_types[i], vars, n);
            norm_ast_type(S, &e->u.lambda.iface, vars, n);
            norm_ast_type(S, &e->u.lambda.ret_type, vars, n);
            for (int i = 0; i < e->u.lambda.cap_count; i++)
                norm_ast_type(S, &e->u.lambda.cap_types[i], vars, n);
            for (int i = 0; i < e->u.lambda.body_count; i++)
                norm_ast_stmt(S, &e->u.lambda.body_items[i], vars, n);
            break;
        case AST_EX_METHOD_REF:
            norm_ast_expr(S, e->u.method_ref.receiver, vars, n);
            norm_ast_type(S, &e->u.method_ref.iface, vars, n);
            norm_ast_type(S, &e->u.method_ref.sam_ret, vars, n);
            break;
        case AST_EX_ARRAY_INIT:
            for (int i = 0; i < e->u.array_init.count; i++)
                norm_ast_expr(S, e->u.array_init.items[i], vars, n);
            break;
        case AST_EX_ASSIGN:
            norm_ast_expr(S, e->u.assign.lhs, vars, n);
            norm_ast_expr(S, e->u.assign.rhs, vars, n);
            break;
        default:
            break;
    }
}

static void norm_ast_stmt(Sema *S, AstStmt *s, const SemTypeVar *vars, int n) {
    if (!s) return;
    norm_ast_type(S, &s->type, vars, n);
    norm_ast_expr(S, s->expr, vars, n);
    norm_ast_expr(S, s->index, vars, n);
    norm_ast_expr(S, s->index2, vars, n);
    norm_ast_expr(S, s->index3, vars, n);
    norm_ast_expr(S, s->object, vars, n);
    for (int i = 0; i < s->arg_count; i++)
        norm_ast_expr(S, s->args[i], vars, n);
    norm_ast_block(S, &s->then_block, vars, n);
    norm_ast_block(S, &s->else_block, vars, n);
    if (s->for_init) norm_ast_stmt(S, s->for_init, vars, n);
    norm_ast_expr(S, s->for_cond, vars, n);
    if (s->for_update) norm_ast_stmt(S, s->for_update, vars, n);
    norm_ast_block(S, &s->for_body, vars, n);
    for (int i = 0; i < s->case_count; i++)
        norm_ast_block(S, &s->cases[i].body, vars, n);
    for (int i = 0; i < s->resource_count; i++) {
        if (!s->resources[i].is_var_ref)
            norm_ast_type(S, &s->resources[i].type, vars, n);
        norm_ast_expr(S, s->resources[i].init, vars, n);
    }
    norm_ast_block(S, &s->try_block, vars, n);
    for (int i = 0; i < s->catch_count; i++)
        norm_ast_block(S, &s->catches[i].body, vars, n);
    if (s->has_finally) norm_ast_block(S, &s->finally_block, vars, n);
    if (s->labeled_stmt) norm_ast_stmt(S, s->labeled_stmt, vars, n);
}

static void norm_ast_block(Sema *S, AstBlock *b, const SemTypeVar *vars, int n) {
    if (!b) return;
    for (int i = 0; i < b->count; i++)
        norm_ast_stmt(S, &b->items[i], vars, n);
}

/* 声明侧泛型第一步：把类/方法类型变量擦除成上界（默认 Object），
   保证签名/描述符/局部变量与调用兼容性检查可用。 */
static void normalize_decl_generics(Sema *S, AstProgram *program) {
    SemTypeVar cvars[64];
    SemTypeVar mvars[128];
    for (int ci = 0; ci < program->class_count; ci++) {
        AstClass *cl = &program->classes[ci];
        int cn = sema_parse_type_vars(S, cl->type_params, cvars, 64);
        for (int i = 0; i < cl->field_count; i++)
            norm_ast_type(S, &cl->fields[i].type, cvars, cn);
        for (int i = 0; i < cl->method_count; i++) {
            AstMethod *m = &cl->methods[i];
            int mn = cn;
            memcpy(mvars, cvars, (size_t)cn * sizeof(mvars[0]));
            mn += sema_parse_type_vars(S, m->type_params, mvars + mn, 128 - mn);
            norm_ast_type(S, &m->return_type, mvars, mn);
            for (int k = 0; k < m->param_count; k++)
                norm_ast_type(S, &m->params[k].type, mvars, mn);
            norm_ast_block(S, &m->body, mvars, mn);
        }
    }
}

int sema_analyze(AstProgram *program, const char *classpath) {
    if (!program) return -1;
    Sema S;
    memset(&S, 0, sizeof(S));
    S.src_name = program->src_name ? program->src_name : "<input>";
    S.program = program;
    /* 编译期类路径 = 平台类库（教学 rt 或显式 --platform）+ 用户 -cp：
       javac 同样隐式包含平台类库，否则 java/lang 下的父类与成员查不到。 */
    char *cpbuf = compiler_build_classpath(classpath);
    if (!cpbuf) return -1;
    S.classpath = cpbuf;

    /* JLS 6.5.5：先把简单名解析成二进制名，之后全流程只用二进制名 */
    if (!program->names_resolved &&
        resolve_unit_names(program, S.classpath) != 0) {
        for (int i = 0; i < S.scratch_count; i++) free(S.scratch[i]);
        free(S.scratch);
        free(cpbuf);
        return -1;
    }

    S.class_count = program->class_count;
    if (S.class_count > 0) {
        S.classes = calloc((size_t)S.class_count, sizeof(*S.classes));
        if (!S.classes) {
            for (int i = 0; i < S.scratch_count; i++) free(S.scratch[i]);
            free(S.scratch);
            free(cpbuf);
            return -1;
        }
        for (int i = 0; i < S.class_count; i++) {
            S.classes[i].decl = &program->classes[i];
            S.classes[i].super = -1;
        }
    }

    /* 声明侧泛型：类型变量先按擦除上界归一化，后续检查与描述符才有一致类型。 */
    normalize_decl_generics(&S, program);

    int rc = -1;
    if (check_class_table(&S, program) != 0) goto done;
    if (check_unit_visibility(&S, program) != 0) goto done;
    /* 具体类必须实现全部抽象方法（含接口里的） */
    for (int i = 0; i < program->class_count; i++) {
        if (check_abstract_impl(&S, i) != 0) goto done;
        if (check_external_iface_impls(&S, i) != 0) goto done;
    }
    /* 覆写返回类型须兼容（含引用协变） */
    for (int i = 0; i < program->class_count; i++) {
        if (check_override_returns(&S, i) != 0) goto done;
    }
    /* 两个无关父接口给了同签名的默认方法时必须自己覆写（JLS 9.4.1.3） */
    for (int i = 0; i < program->class_count; i++) {
        if (check_default_conflicts(&S, i) != 0) goto done;
    }
    /* 构造器链必须先规范化：补默认构造器、补隐式 super()，
       之后 resolve/typecheck 就能把构造器调用当普通语句处理 */
    for (int i = 0; i < program->class_count; i++) {
        if (normalize_ctors(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (setup_capture_class(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (setup_inner_class(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (pass_resolve(&S, &program->classes[i]) != 0) goto done;
        if (pass_typecheck(&S, &program->classes[i]) != 0) goto done;
        if (pass_returns(&S, &program->classes[i]) != 0) goto done;
    }
    rc = S.failed ? -1 : 0;
done:
    locals_free(&S);
    for (int i = 0; i < S.class_count; i++) free(S.classes[i].ifaces);
    free(S.classes);
    free(cpbuf);

    /* AstTypeRef.cls/sig 可能仍指向 scratch；把所有权移交给 AST，等 lower
       完成后由 ast_free 释放，避免 sema 结束后 lower 读到悬空字符串。 */
    if (program->sema_strings) {
        for (int i = 0; i < program->sema_string_count; i++)
            free(program->sema_strings[i]);
        free(program->sema_strings);
    }
    program->sema_strings = S.scratch;
    program->sema_string_count = S.scratch_count;
    program->sema_string_cap = S.scratch_cap;
    S.scratch = NULL;
    S.scratch_count = 0;
    S.scratch_cap = 0;
    return rc;
}
