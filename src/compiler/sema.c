#include "sema.h"
#include "ast.h"
#include "classfile.h"
#include "classpath.h"
#include "csg.h"
#include "loader.h"
#include "names.h"
#include "compiler.h"
#include "sym.h"
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct {
    char **names;
    AstTypeRef *types;
    int *uids;              /* 灞€閮ㄥ０鏄庡敮涓€缂栧彿锛岀敤浜?effectively final */
    int *finals;            /* 1=final 灞€閮ㄥ彉閲忥紙澹版槑鍚庝笉鍙啀璧嬪€硷級 */
    int *const_kind;        /* ConstKind锛?=闈炲父閲?*/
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

/* resolve 鏈熻涓嬬殑鎹曡幏鐐癸細鏂规硶缁撴潫鏃跺鐓?mutated_uids 鍋?effectively final 妫€鏌?*/
typedef struct {
    AstExpr *site;          /* lambda 鎴栨柟娉曞紩鐢ㄨ妭鐐癸紙瀹氫綅璇婃柇锛?*/
    int uid;
} EfinalCap;

/* 绫诲瀷琛ㄧ殑涓€椤癸細涓€涓凡澹版槑鐨勭被鍨嬶紙绫绘垨鎺ュ彛锛夈€?   绫荤殑 super 鎸囩埗绫伙紝鎺ュ彛鐨?super 鎭掍负 -1锛堢埗鎺ュ彛閮借鍦?ifaces 閲岋級锛?   杩欐牱銆岀被缁ф壙閾俱€嶄笌銆屾帴鍙ｆ墿灞曞浘銆嶄袱绉嶅叧绯讳笉浼氭贩鍦ㄤ竴璧枫€?*/
typedef struct {
    const AstClass *decl;
    int super;          /* 鐖剁被鍦ㄨ〃閲岀殑涓嬫爣锛?1 琛ㄧず java/lang/Object 鎴栨帴鍙?*/
    int *ifaces;        /* 鐩存帴鐖舵帴鍙ｄ笅鏍囷紝闀垮害 iface_count */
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
    const AstClass *cls;        /* 褰撳墠姝ｅ湪鍒嗘瀽鐨勭被 */
    const AstMethod *method;
    const char *classpath;
    int in_instance_field_init; /* 姝ｅ湪妫€鏌ラ潪 static 瀛楁鍒濆鍖栧紡 */
    ClassInfo *classes;
    int class_count;
    /* 类名 → classes 下标 的 O(1) 哈希（sym.c 的 sym_index）。
       sema 阶段类表与类名均不变（setup_* 只改成员不改名），建立一次全程有效；
       键经 sym_name 驻留快照，悬垂风险为零。NULL 时退回原线性扫描。 */
    void *cls_hash;
    SemaLocals locals;
    int *marks;
    int mark_count;
    int mark_cap;
    char **scratch;             /* 澶栭儴鎻忚堪绗﹁В鏋愬嚭鐨勭被鍚嶏紝鍒嗘瀽缁撴潫鏃剁粺涓€閲婃斁 */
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
    /* 褰撳墠鎵€鍦ㄧ殑 try 鍧?catch 涓婁笅鏂囷紙浠?try 浣撲笌璧勬簮鍒濆鍖栨湡闂村帇鏍堬級 */
    struct {
        const AstCatch *catches;
        int count;
    } try_ctx[32];
    int try_depth;
    /* lambda 体的受检异常上下文：目标 SAM 的 throws 子句（JLS 15.27.2） */
    char **lambda_throws_names;
    int lambda_throws_count;
    int failed;
    /* lambda 鎹曡幏鍒嗘瀽锛歜ody resolve 鏃惰褰曟瘡涓€灞?lambda 鐨勫鍥村眬閮ㄥ彉閲?*/
    struct {
        AstExpr *node;
        int base_count;
    } lambdas[32];
    int lambda_depth;
    /* lambda 浣撶殑 return 鐩爣绫诲瀷锛堣鐩栧綋鍓嶆柟娉曡繑鍥炵被鍨嬶級 */
    AstTypeRef ret_override;
    int has_ret_override;
    /* 娉涘瀷鏂规硶杩斿洖鍙橀噺鎺ㄦ柇锛歭ambda 棣栬疆鎸夋摝闄や笂鐣屾鏌ユ椂鏀堕泦瀹為檯 return 绫诲瀷銆?*/
    AstTypeRef lambda_join_ret;
    int lambda_has_return;
    int lambda_return_collect;
    /* effectively final锛氬綋鍓嶆柟娉曞唴灞€閮ㄨ祴鍊间笌鎹曡幏鐧昏 */
    int next_local_uid;
    int *mutated_uids;
    int mutated_count;
    int mutated_cap;
    EfinalCap *efinal_caps;
    int efinal_count;
    int efinal_cap;
    /* final 瀛楁鍦ㄥ綋鍓嶆柟娉曞唴宸茶祴鍊艰繃鐨勫０鏄庢寚閽堬紙姣忔柟娉曢噸缃級锛?       鐢ㄦ潵鎷︽瀯閫犲櫒/<clinit> 閲岀殑浜屾璧嬪€笺€?*/
    const AstField **final_written;
    int final_written_count;
    int final_written_cap;
    /* static final 甯搁噺瀛楁鐨勬寜闇€姹傚€肩紦瀛橈紱status: 1=姹傚€间腑,2=甯搁噺,3=闈炲父閲?*/
    const AstField **const_fields;
    unsigned char *const_field_status;
    unsigned char *const_field_kind;
    int32_t *const_field_values;
    int64_t *const_field_long_values;
    int const_field_count;
    int const_field_cap;
    /* 外部类 diamond 构造器的目标类型签名（供实参 Class<T> 等按目标绑定类类型变量）。 */
    const char *diamond_expected_sig;
    /* 当前正在定型的调用上的显式方法类型实参，如 <HK, HV>。 */
    const char *explicit_method_type_args;
    /* 外部注解类元数据缓存（@Retention / @Repeatable） */
    struct {
        char name[192];
        int found;
        int retention;
        char repeatable[192];
    } anno_meta_cache[64];
    int anno_meta_count;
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
static int is_checked_exception_type(Sema *S, AstTypeRef t);

static int sema_trial_suppress = 0;
static void fail_at(Sema *S, int line, int col, const char *msg) {
    if (S->failed) return;
    if (sema_trial_suppress) {
        S->failed = 1;
        return;
    }
    const char *src = (S->cls && S->cls->src_name && S->cls->src_name[0])
                          ? S->cls->src_name
                          : S->src_name;
    fprintf(stderr, "%s:%d:%d: error: %s\n", src, line, col, msg);
    S->failed = 1;
}

/* 鏍囩鐩爣璇彞鐨勫惊鐜睘鎬э細宓屽鏍囩灞曞紑鍒版渶缁堣鍙ュ垽鏂€?*/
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
    /* byte/short/char/boolean 鍦?JVM 鎿嶄綔鏁版爤涓婇兘浣跨敤 int 妲斤紱
       婧愮爜绫诲瀷鍏煎鎬х敱 ty_assignable / invocation_arg_compatible 鍗曠嫭绾︽潫銆?*/
    return t.kind == AST_TY_INT || t.kind == AST_TY_BOOL ||
           t.kind == AST_TY_BYTE || t.kind == AST_TY_SHORT ||
           t.kind == AST_TY_CHAR;
}

/* 闇€瑕佹暟鍊兼彁鍗囩殑鏁存暟杩愮畻鎿嶄綔鏁帮紱涓嶅寘鍚?boolean銆?*/
static int is_integral_type(AstTypeRef t) {
    return t.kind == AST_TY_INT || t.kind == AST_TY_BYTE ||
           t.kind == AST_TY_SHORT || t.kind == AST_TY_CHAR ||
           t.kind == AST_TY_LONG;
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

/* 鏁板€肩被鍨嬬殑 JVM 鍒嗙被绛夌骇锛沚oolean 涓嶅弬涓庢暟鍊煎鍖栥€?*/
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

/* ---------- 瀛楃涓蹭笌绫诲瀷琛?---------- */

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

/* 鍙眰鍊艰祴鍊艰浆鎹?switch 鏍囩/涓夊厓鏉′欢闇€瑕佺殑缂栬瘧鏈熷父閲忚〃杈惧紡锛?   闈炲父閲忋€佹诞鐐广€丼tring銆佹柟娉曡皟鐢ㄧ瓑杩斿洖 0銆?*/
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
static int is_enum_class_name(Sema *S, const char *cls);
static AstTypeRef type_of(Sema *S, AstExpr *e);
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

/* 涓夊厓寮曠敤姹囧悎鐐规樉寮忚ˉ checkcast锛屼娇涓や釜鍒嗘敮鍦ㄥ瓧鑺傜爜 StackMap 涓叿鏈夌浉鍚岀殑
   鍏叡鐖剁被鍨嬶紱寮曠敤瀹藉寲/鍚戜笅杞瀷鍦ㄨ繍琛屾湡浠嶇敱 JVM 鏍￠獙銆?*/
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

/* 瑁呯杞崲鍦?AST 灞傝惤鎴?Wrapper.valueOf(primitive)锛屼娇 lower/codegen 缁х画璧?   鏅€氶潤鎬佽皟鐢ㄩ摼璺紱JDK 瀛楄妭鐮佹牎楠屽櫒涔熻兘鐪嬪埌鏍囧噯 invokestatic銆?*/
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
        /* AST 閲婃斁浼氱粺涓€閲婃斁鍏朵綑瀛楁锛涜繖閲屽彧闇€琛ヤ笂 OOM 璇婃柇銆?*/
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

/* 鎷嗙鍦?AST 灞傝惤鎴?Wrapper.xxxValue() 铏氳皟鐢紝缁х画澶嶇敤鏅€氬疄渚嬫柟娉曚唬鐮佺敓鎴愩€?*/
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
    call->u.call.synthetic = 1;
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

/* 鐩爣涓哄師濮嬬被鍨嬫椂鎷嗙锛涙媶绠卞悗鐨勫鍖?甯搁噺绐勫寲浠嶄氦缁欐暟鍊奸€傞厤澶勭悊銆?   绫诲瀷涓嶅尮閰嶆椂涓嶅湪杩欓噷鎶ラ敊锛屼繚鐣欒皟鐢ㄧ偣鍘熸湁鐨?assignment/invocation 璇婃柇銆?*/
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

/* 鏁板€艰繍绠楃娌℃湁棰勫厛缁欏畾鐩爣绫诲瀷锛氬彧瑕佹搷浣滄暟鏄寘瑁呯被鍨嬶紝灏辨寜鍏剁簿纭師濮嬬被鍨嬫媶绠便€?   ==/!= 涓や釜鍖呰寮曠敤鐩搁亣鏃朵笉鑳借蛋杩欓噷锛屽惁鍒欎細閿欒鍦版妸寮曠敤姣旇緝鍙樻垚鍊兼瘮杈冦€?*/
static int adapt_unbox_operand(Sema *S, AstExpr **ep) {
    AstExpr *e = ep ? *ep : NULL;
    if (!e || unboxed_type_ref(e->ty).kind == AST_TY_VOID) return 0;
    return synthesize_unbox_call(S, ep);
}

/* 鏁板€奸€傞厤锛氳法鍒嗙被瀹藉寲锛屾垨鍦ㄥ厑璁告椂鍚堟垚绐勫寲 cast銆?*/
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
    /* 鏂规硶瀹炲弬/浜屽厓鎻愬崌绛夋棦鏈夎矾寰勪粛鐢辫皟鐢ㄧ偣鍐冲畾鏄惁鍏佽绐勫寲锛?       褰撳墠淇濈暀鏁欏缂栬瘧鍣ㄦ鍓嶇殑绐勫寲閫傞厤琛屼负銆?*/
    return adapt_numeric_ex(S, ep, dst, 1);
}

static int invocation_numeric_allowed(AstTypeRef dst, AstTypeRef src);

/* 璋冪敤/璧嬪€艰浆鎹㈠叡鐢ㄧ殑鏁板€肩洰鏍囧睍寮€锛氱簿纭寘瑁呯洰鏍囧厛灞曞紑鎴愬叾鍘熷绫诲瀷锛?   浣?int鈫抣ong鈫扡ong銆両nteger鈫抣ong 绛夌粍鍚堣浆鎹㈣兘澶嶇敤鍚屼竴濂楀鍖栭€昏緫銆?*/
static AstTypeRef numeric_conversion_target(AstTypeRef dst, AstExpr *e) {
    AstTypeRef box_prim = unboxed_type_ref(dst);
    if (box_prim.kind != AST_TY_VOID && e &&
        numeric_category(e->ty) >= 0) {
        return box_prim;
    }
    return dst;
}

/* JLS 5.3 璋冪敤涓婁笅鏂囷細鍙悎鎴愬鍖栬浆鎹紱绐勫寲蹇呴』鐢辨簮鐮佹樉寮?cast銆?*/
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

/* JLS 5.2 璧嬪€间笂涓嬫枃锛氱獎鍖栧彧鎺ュ彈鍙〃绀虹殑 int 甯搁噺锛涘鍚堣祴鍊肩敱 JLS 鑷姩 cast銆?*/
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

/* 澶嶅悎璧嬪€?op= 鐨勮繍绠楃被鍨嬶細鏅€氳繍绠楃鎸変簩鍏冩暟鍊兼彁鍗囷紱绉讳綅杩愮畻绗﹀垎鍒彁鍗囥€?   鐩爣鏃у€肩敱 codegen 鎸夌洰鏍囩被鍨嬭鍑猴紝鍥犳杩欓噷鍙€傞厤鍙冲€笺€?*/
static int prepare_compound_rhs(Sema *S, AstTypeRef dst, AstExpr **rhs,
                                AstBinOp op, int line, int col,
                                AstTypeRef *result_type) {
    AstExpr *e = rhs ? *rhs : NULL;
    if (!e) return 0;
    if (adapt_unbox_expr(S, rhs, dst) != 0) return -1;
    e = rhs ? *rhs : NULL;
    /* 布尔复合赋值：|= &= ^= 等同逻辑/位运算后写回 boolean。 */
    if ((dst.kind == AST_TY_BOOL || unboxed_type_ref(dst).kind == AST_TY_BOOL) &&
        (op == AST_OP_AND || op == AST_OP_OR || op == AST_OP_XOR) &&
        (e->ty.kind == AST_TY_BOOL ||
         unboxed_type_ref(e->ty).kind == AST_TY_BOOL)) {
        if (result_type) *result_type = ast_ty_builtin(AST_TY_BOOL);
        return 0;
    }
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
    if (shift) {
        /* 移位量不随左操作数扩宽为 long：7 仍是 int，不能生成 i2l；
           只有原本就是 long 的移位量才保留 long，由代码生成转成 int。 */
        AstType target = (rc == 1) ? AST_TY_LONG : AST_TY_INT;
        if (adapt_numeric_ex(S, rhs, ast_ty_builtin(target), 0) != 0)
            return -1;
    } else if (adapt_numeric_ex(S, rhs, promoted, 0) != 0) {
        return -1;
    }
    if (result_type) *result_type = promoted;
    return 0;
}

/* 全局驻留名池（javac: util.Names）：同一文本整个编译期只有一份副本，
   比较可退化为指针比较；由 Symtab 生命周期统一释放（symtab_reset）。
   返回值只借用不拥有——绝不 free；赋值目标必须是「借用语义」字段
   （AstTypeRef.cls/.sig、generic_sig、erased_desc 等，已审计）。
   旧实现的 scratch 移交机制因此退化为空操作，保留字段不删。 */
static const char *sema_intern(Sema *S, const char *s) {
    (void)S;
    return sym_name(s);
}

static int class_index(const Sema *S, const char *name) {
    if (!S || !name) return -1;
    /* O(1) 快路径：哈希键是建立时的类名驻留快照；sema 阶段类名不变，
       查找结果与逐项 strcmp 扫描一致。 */
    if (S->cls_hash) return sym_index_get(S->cls_hash, name);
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

/* src 鏄惁鏄?dst 鏈韩銆乨st 鐨勫瓙绫伙紝鎴栬€咃紙浼犻€掑湴锛夊疄鐜颁簡 dst 杩欎釜鎺ュ彛銆?   涓ゅ紶鍥捐涓€璧疯蛋锛氬厛娌?super 閾撅紙绫荤户鎵匡級锛屽啀瀵归摼涓婃瘡涓被鍨嬬殑鐩存帴鎺ュ彛
   閫掑綊鈥斺€旇繖姝ｆ槸 JLS 4.10.2 鐨勫瓙绫诲瀷瀹氫箟銆?*/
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

/* src 鏄惁鏄?dst 鐨勫悓绫绘垨瀛愮被锛堝惈鎺ュ彛瀹炵幇鍏崇郴锛?*/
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
    /* 外部类直接父类：走 Symtab 懒加载缓存——每个类至多读盘+解析一次，
       子类型链上反复回访同一外部类不再重复 I/O。 */
    return symtab_external_super(name, S->classpath, buf, cap);
}

static int classpath_is_interface(Sema *S, const char *name) {
    if (!name) return -1;
    /* 走 Symtab 懒加载缓存；-1（找不到/解析失败）与 0/1（标志位）语义
       与原实现一致：调用方用 <0 区分 unknown 与 非接口 两种诊断。 */
    SymClass *sc = symtab_external(name, S->classpath);
    if (!sc || !sc->cf) return -1;
    return (sc->cf->access_flags & ACC_INTERFACE) ? 1 : 0;
}

static int binary_is_subtype_named(const Sema *S, const char *src, const char *dst,
                                   int depth) {
    if (!src || !dst || depth > 32) return 0;
    if (strcmp(src, dst) == 0) return 1;
    int si = class_index(S, src);
    int di = class_index(S, dst);
    if (si >= 0 && di >= 0) return class_is_sub(S, si, di);

    char sup[256];
    if (classpath_super_name(S, src, sup, sizeof(sup)) == 0) {
        if (getenv("CSGC_DEBUG_NAME"))
            fprintf(stderr, "[SUBTYPE] %s -> %s ? %s\n", src, sup, dst);
        if (binary_is_subtype_named(S, sup, dst, depth + 1))
            return 1;
    } else if (getenv("CSGC_DEBUG_NAME")) {
        fprintf(stderr, "[SUBTYPE] super read fail: %s (cp=%.*s)\n", src, 120, S->classpath ? S->classpath : "(null)");
    }

    if (si >= 0) {
        const AstClass *k = S->classes[si].decl;
        if (k) {
            if (k->super_name &&
                strcmp(k->super_name, src) != 0 &&
                binary_is_subtype_named(S, k->super_name, dst, depth + 1))
                return 1;
            for (int i = 0; i < k->iface_count; i++) {
                if (k->ifaces[i] &&
                    binary_is_subtype_named(S, k->ifaces[i], dst, depth + 1))
                    return 1;
            }
        }
        return 0;
    }

    /* 外部类接口图：Symtab 缓存（同一外部类至多解析一次） */
    const ClassFile *cf = symtab_external_cf(src, S->classpath);
    if (!cf) return 0;
    for (uint16_t i = 0; i < cf->interfaces_count; i++) {
        uint16_t name_idx = cf->cp[cf->interfaces[i]].u.class_ref.name_index;
        const char *iname = cf_utf8(cf, name_idx);
        if (iname && binary_is_subtype_named(S, iname, dst, depth + 1)) {
            return 1;
        }
    }
    return 0;
}

static int is_ref_type(AstTypeRef t);

static int is_missing_throwable_name(const char *name) {
    if (!name) return 0;
    const char *b = strrchr(name, '/');
    b = b ? b + 1 : name;
    size_t l = strlen(b);
    if (strcmp(b, "Throwable") == 0) return 1;
    if (l > 9 && strcmp(b + l - 9, "Exception") == 0) return 1;
    if (l > 5 && strcmp(b + l - 5, "Error") == 0) return 1;
    return 0;
}

static int type_is_throwable(Sema *S, AstTypeRef t) {
    if (!is_ref_type(t)) return 0;
    if (t.kind != AST_TY_OBJECT || !t.cls) return 0;
    if (class_index(S, t.cls) < 0 && !cp_has_class(S->classpath, t.cls)) return 0;
    return binary_is_subtype_named(S, t.cls, "java/lang/Throwable", 0) ||
           binary_is_subtype_named(S, t.cls, "Throwable", 0) ||
           is_missing_throwable_name(t.cls);
}

/* 涓や釜绫绘槸鍚﹀悓涓€涓寘锛圝LS 6.6锛夈€傚悕瀛楅兘鏄簩杩涘埗鍚嶏紝鍙栨渶鍚庝竴涓?'/' 涔嬪墠鐨勯儴鍒嗘瘮杈冿紱
   榛樿鍖咃紙娌℃湁 '/'锛変箣闂磋涓哄悓鍖呫€?*/
static int same_package(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *sa = strrchr(a, '/');
    const char *sb = strrchr(b, '/');
    size_t na = sa ? (size_t)(sa - a) : 0;
    size_t nb = sb ? (size_t)(sb - b) : 0;
    return na == nb && (na == 0 || strncmp(a, b, na) == 0);
}

/* JLS 6.6 鐨勮闂垽瀹氾細褰撳墠绫伙紙S->cls锛夎兘鍚﹁闂?decl_cls 閲屽０鏄庣殑鎴愬憳銆?   private 鍙鏈被寮€鏀撅紱protected 鍦ㄥ悓鍖呭唴绛夊悓 public锛岃法鍖呰繕瑕佹眰浣跨敤鏂规槸
   澹版槑鏂圭殑瀛愮被锛涘寘鍙鍙湪鍚屽寘鍐呮垚绔嬨€?*/
static int same_nest_host(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *da = strchr(a, '$');
    const char *db = strchr(b, '$');
    size_t la = da ? (size_t)(da - a) : strlen(a);
    size_t lb = db ? (size_t)(db - b) : strlen(b);
    return la == lb && strncmp(a, b, la) == 0;
}

/* use_cls 的父类链上是否出现 decl_cls（decl_cls 可以是外部类，如 java/lang/Enum）。 */
static int class_chain_has(Sema *S, const char *use_cls, const char *decl_cls) {
    if (!use_cls || !decl_cls) return 0;
    const char *cur = use_cls;
    for (int guard = 0; cur && guard < 64; guard++) {
        if (strcmp(cur, decl_cls) == 0) return 1;
        int ci = class_index(S, cur);
        if (ci < 0) break;
        const AstClass *c = S->classes[ci].decl;
        if (!c) break;
        cur = c->super_name;
    }
    return 0;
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
            if (same_package(use_cls, decl_cls) ||
                class_is_sub(S, class_index(S, use_cls), class_index(S, decl_cls)) ||
                class_chain_has((Sema *)S, use_cls, decl_cls) ||
                binary_is_subtype_named(S, use_cls, decl_cls, 0))
                return 1;
            if (use_cls) {
                const char *d = strchr(use_cls, '$');
                if (d) {
                    size_t hl = (size_t)(d - use_cls);
                    if (hl > 0 && hl < 512) {
                        char host[512];
                        memcpy(host, use_cls, hl);
                        host[hl] = 0;
                        if (same_package(host, decl_cls) ||
                            class_chain_has((Sema *)S, host, decl_cls) ||
                            binary_is_subtype_named(S, host, decl_cls, 0))
                            return 1;
                    }
                }
            }
            return 0;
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

/* 璁块棶琚嫆鏃剁殑璇婃柇锛坖avac 鐨勬帾杈烇細'm()' has private access in A锛?*/
static int access_check(Sema *S, int access, const char *decl_cls,
                        const char *what, int line, int col) {
    if (access_allowed(S, access, decl_cls)) return 0;
    /* 鎺緸瀵归綈 javac锛歴ecret has private access in Vault */
    char msg[224];
    snprintf(msg, sizeof(msg), "%s has %s access in %s", what,
             access_text(access), decl_cls ? decl_cls : "?");
    fail_at(S, line, col, msg);
    return -1;
}

/* 内部类访问不同包父类 protected 实例成员：JVM 的 protected 访问检查按当前
   类判定，内部类本身不是父类子类，因此需要在外层子类上生成 synthetic
   accessor，再把调用改写成外层类上的包内可见实例方法。 */
typedef struct PendingAccessor {
    char *host;
    char *name;
    char *target_name;
    char *target_desc;
    int is_static;
    int line;
    int col;
    struct PendingAccessor *next;
} PendingAccessor;

static PendingAccessor *g_pending_accessors;

static int sema_parse_method_desc_types(Sema *S, const char *desc,
                                        AstTypeRef *params, int max,
                                        int *out_pc, AstTypeRef *out_ret);

static const char *protected_accessor_host(Sema *S, int access,
                                           const char *decl_cls) {
    if (access != AST_ACCESS_PROTECTED || !S || !S->cls || !S->cls->name ||
        !decl_cls)
        return NULL;
    const char *use = S->cls->name;
    if (same_package(use, decl_cls)) return NULL;
    if (class_chain_has(S, use, decl_cls) ||
        binary_is_subtype_named(S, use, decl_cls, 0))
        return NULL;
    const char *dollar = strchr(use, '$');
    if (!dollar || dollar == use) return NULL;
    char host[512];
    size_t hl = (size_t)(dollar - use);
    if (hl >= sizeof(host)) return NULL;
    memcpy(host, use, hl);
    host[hl] = 0;
    int hi = class_index(S, host);
    if (hi < 0) return NULL;
    const AstClass *hc = S->classes[hi].decl;
    if (!hc || !hc->name) return NULL;
    if (!same_package(host, decl_cls) &&
        !class_chain_has(S, hc->name, decl_cls) &&
        !binary_is_subtype_named(S, hc->name, decl_cls, 0))
        return NULL;
    return hc->name;
}

static char *sema_request_accessor(Sema *S, const char *host,
                                   const char *target_name,
                                   const char *target_desc, int is_static,
                                   int line, int col) {
    int hi = class_index(S, host);
    if (hi < 0 || !target_name || !target_desc) return NULL;
    AstClass *hc = (AstClass *)S->classes[hi].decl;
    if (!hc) return NULL;
    for (PendingAccessor *p = g_pending_accessors; p; p = p->next) {
        if (p->is_static == is_static && strcmp(p->host, host) == 0 &&
            strcmp(p->target_name, target_name) == 0 &&
            strcmp(p->target_desc, target_desc) == 0)
            return p->name;
    }
    for (int i = 0; i < 4096; i++) {
        char cand[32];
        snprintf(cand, sizeof(cand), "access$%03d", i);
        int used = 0;
        for (int m = 0; m < hc->method_count; m++) {
            if (hc->methods[m].name && strcmp(hc->methods[m].name, cand) == 0) {
                used = 1;
                break;
            }
        }
        for (PendingAccessor *p = g_pending_accessors; !used && p; p = p->next) {
            if (strcmp(p->host, host) == 0 && strcmp(p->name, cand) == 0)
                used = 1;
        }
        if (used) continue;
        PendingAccessor *p = calloc(1, sizeof(*p));
        if (!p) return NULL;
        p->host = dup_text(host);
        p->name = dup_text(cand);
        p->target_name = dup_text(target_name);
        p->target_desc = dup_text(target_desc);
        p->is_static = is_static;
        p->line = line;
        p->col = col;
        if (!p->host || !p->name || !p->target_name || !p->target_desc) {
            free(p->host); free(p->name); free(p->target_name);
            free(p->target_desc); free(p);
            return NULL;
        }
        p->next = g_pending_accessors;
        g_pending_accessors = p;
        return p->name;
    }
    return NULL;
}

static void sema_free_pending_accessors(void) {
    PendingAccessor *p = g_pending_accessors;
    while (p) {
        PendingAccessor *n = p->next;
        free(p->host);
        free(p->name);
        free(p->target_name);
        free(p->target_desc);
        free(p);
        p = n;
    }
    g_pending_accessors = NULL;
}

/* 把收集到的 protected accessor 注入外层类 AST；放在 sema 全部检查之后，
   避免半成品合成方法被常规 sema 遍历再次类型检查。 */
static int sema_flush_accessors(Sema *S) {
    for (PendingAccessor *p = g_pending_accessors; p; p = p->next) {
        AstClass *hc = NULL;
        for (int i = 0; i < S->program->class_count; i++) {
            if (S->program->classes[i].name &&
                strcmp(S->program->classes[i].name, p->host) == 0) {
                hc = &S->program->classes[i];
                break;
            }
        }
        if (!hc) continue;
        AstTypeRef ptypes[32];
        AstTypeRef rtype;
        int pc = 0;
        if (!sema_parse_method_desc_types(S, p->target_desc, ptypes, 32,
                                          &pc, &rtype))
            return -1;
        AstMethod am;
        memset(&am, 0, sizeof(am));
        am.name = dup_text(p->name);
        am.line = p->line;
        am.col = p->col;
        am.return_type = rtype;
        am.is_static = p->is_static;
        am.access = AST_ACCESS_PACKAGE;
        am.param_count = pc;
        if (pc > 0) {
            am.params = calloc((size_t)pc, sizeof(AstParam));
            if (!am.params) return -1;
            for (int k = 0; k < pc; k++) {
                char pn[16];
                snprintf(pn, sizeof(pn), "p%d", k);
                am.params[k].name = dup_text(pn);
                am.params[k].type = ptypes[k];
            }
        }
        AstExpr *call = ast_alloc_expr();
        if (!am.name || !call) return -1;
        call->kind = AST_EX_CALL;
        call->line = p->line;
        call->col = p->col;
        call->ty = rtype;
        call->u.call.owner = NULL;
        call->u.call.decl_owner = dup_text(hc->name);
        call->u.call.name = dup_text(p->target_name);
        call->u.call.desc = dup_text(p->target_desc);
        call->u.call.invoke_kind = p->is_static ? AST_CALL_STATIC
                                                : AST_CALL_VIRTUAL;
        call->u.call.varargs_pack_from = -1;
        if (!p->is_static) {
            AstExpr *th = ast_alloc_expr();
            if (!th) return -1;
            th->kind = AST_EX_NAME;
            th->line = p->line;
            th->col = p->col;
            th->ty = ast_ty_object(hc->name);
            th->u.name.name = dup_text("this");
            th->u.name.is_field = 0;
            call->u.call.receiver = th;
        }
        if (pc > 0) {
            call->u.call.args = calloc((size_t)pc, sizeof(AstExpr *));
            if (!call->u.call.args) return -1;
            for (int k = 0; k < pc; k++) {
                AstExpr *a = ast_alloc_expr();
                if (!a) return -1;
                a->kind = AST_EX_NAME;
                a->line = p->line;
                a->col = p->col;
                a->ty = ptypes[k];
                a->u.name.name = dup_text(am.params[k].name);
                a->u.name.is_field = 0;
                call->u.call.args[call->u.call.arg_count++] = a;
            }
        }
        AstStmt *st = calloc(1, sizeof(AstStmt));
        if (!st) return -1;
        st->line = p->line;
        st->col = p->col;
        st->kind = (rtype.kind == AST_TY_VOID) ? AST_ST_EXPR : AST_ST_RETURN;
        st->expr = call;
        am.body.items = st;
        am.body.count = 1;
        AstMethod *grown = realloc(hc->methods,
                                   (size_t)(hc->method_count + 1) * sizeof(AstMethod));
        if (!grown) return -1;
        hc->methods = grown;
        hc->methods[hc->method_count++] = am;
    }
    sema_free_pending_accessors();
    return 0;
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

/* 绮剧‘鍖呰寮曠敤绫诲瀷 鈫?鍘熷绫诲瀷锛汵umber/Serializable 绛夎秴绫诲瀷涓嶅弬涓庢媶绠便€?*/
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

/* 鏁欏鐗?lambda 杩斿洖鍊煎悎骞讹細鍘熷绫诲瀷鍏堝綊涓€鍒板寘瑁呯被鍨嬶紱鍚屼竴绫诲瀷淇濈暀锛?   涓嶅悓寮曠敤绫诲瀷鍥為€€鍒?Object銆傚畬鏁?JLS lub 杩樹細澶勭悊鍏叡鐖剁被/鎺ュ彛涓庢暟缁勫崗鍙樸€?*/
static AstTypeRef join_lambda_return(AstTypeRef a, AstTypeRef b) {
    if (a.kind == AST_TY_VOID) return b;
    if (b.kind == AST_TY_VOID) return a;
    if (!is_ref_type(a)) a = boxed_type_ref(a);
    if (!is_ref_type(b)) b = boxed_type_ref(b);
    if (a.kind == AST_TY_VOID || b.kind == AST_TY_VOID)
        return ast_ty_builtin(AST_TY_VOID);
    if (ty_same(a, b)) return a;
    /* null 的类型是底类型：与任意引用类型求并仍是该引用类型。
       例如 lambda 里 return tokenVo 与 return null 的结果应是 TokenVO，而不是 Object。 */
    if (a.kind == AST_TY_OBJECT && !a.cls && is_ref_type(b)) return b;
    if (b.kind == AST_TY_OBJECT && !b.cls && is_ref_type(a)) return a;
    return ast_ty_object("java/lang/Object");
}

static int is_java_object_type(AstTypeRef t) {
    return t.kind == AST_TY_OBJECT && t.cls &&
           (strcmp(t.cls, "Object") == 0 || strcmp(t.cls, "java/lang/Object") == 0);
}

/* JLS 4.10.3锛氫换浣曟暟缁勭被鍨嬮兘鐩存帴瀹炵幇 Cloneable 涓?java.io.Serializable銆?*/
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

    /* 绮剧‘鍖呰鐩爣锛氬厑璁稿厛鍋氬師濮嬪鍖栵紙璋冪敤涓婁笅鏂囷級鎴栧父閲忕獎鍖栵紙璧嬪€间笂涓嬫枃锛夛紝
       鐪熸鐨勫彲琛ㄧず鎬х敱閫傞厤闃舵鎸変笂涓嬫枃鍐嶆鏌ャ€?*/
    AstTypeRef dst_prim = unboxed_type_ref(dst);
    if (dst_prim.kind != AST_TY_VOID) {
        if (dst_prim.kind == AST_TY_BOOL || src.kind == AST_TY_BOOL)
            return dst_prim.kind == AST_TY_BOOL && src.kind == AST_TY_BOOL;
        if (numeric_category(dst_prim) < 0 || numeric_category(src) < 0)
            return 0;
        if (is_int_type(dst_prim) && is_int_type(src)) return 1;
        return invocation_numeric_allowed(dst_prim, src);
    }

    /* 瑁呯鍚庡彲缁х画璧板紩鐢ㄥ鍖栵細Integer <: Number/Serializable/Object銆?*/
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

    /* 外部类接口闭包：Symtab 缓存 */
    const ClassFile *cf = symtab_external_cf(name, S->classpath);
    if (!cf) return;
    for (uint16_t i = 0; i < cf->interfaces_count; i++) {
        const char *iname =
            cf_utf8(cf, cf->cp[cf->interfaces[i]].u.class_ref.name_index);
        if (iname)
            collect_interface_closure(S, iname, out, count, cap, depth + 1);
    }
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

/* 鏁欏鐗?JLS 寮曠敤 lub锛氫紭鍏堝彇闈?Object 鐨勫叕鍏辩被鐖剁被鍨嬶紱鍚﹀垯鍦ㄥ叕鍏辨帴鍙ｉ棴鍖呬腑
   鍙栦竴涓‘瀹氭帴鍙ｄ綔涓烘摝闄や唬琛ㄣ€傚畬鏁翠氦鍙夌被鍨嬬殑澶氫釜杈圭晫浠嶇敱 poly 鐩爣绫诲瀷鍜?   checkcast 鍒嗘媴锛孉stTypeRef 鏆備笉淇濆瓨 intersection 鍒楄〃銆?*/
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

    /* 鏀堕泦涓や晶鍏卞悓瀹炵幇鐨勬帴鍙ｏ紝鍐嶈繃婊ゆ帀琚彟涓€涓叕鍏辨帴鍙ｄ弗鏍肩户鎵跨殑鍊欓€夛紝
       寰楀埌 JLS 鎰忎箟涓嬬殑鏋佸ぇ鐗瑰寲鎺ュ彛浠ｈ〃锛堝 PA/PB 鍚屾椂瀹炵幇 P1銆丳2 涓?       P2 extends P1 鏃堕€?P2锛岃€屼笉鏄０鏄庨『搴忛噷鍏堝嚭鐜扮殑 P1锛夈€?*/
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
            /* 澶氫釜浜掍笉鍙瘮鐨勬瀬澶ф帴鍙ｅ搴斾氦鍙夌被鍨嬶紝AstTypeRef 灏氫笉鑳戒繚瀛?               杈圭晫鍒楄〃锛涙部鐢ㄥ彇棣栦釜鏋佸ぇ鎺ュ彛浣滀负鎿﹂櫎浠ｈ〃鐨勪繚瀹堢瓥鐣ャ€?*/
            return sema_intern(S, common[i]);
        }
    }
    /* 鍙湁 Object 鍏叡杈圭晫鏃舵部鐢ㄦ棫鐨勫鏉?Object 姹囧悎锛屼笉棰濆鎻掑叆 checkcast銆?*/
    return NULL;
}

/* 绮剧‘鍖呰绫婚兘鏄?final锛屼笖鐖剁被/鎺ュ彛闆嗗悎鍥哄畾锛涗袱涓棤鐖跺瓙/瀹炵幇鍏崇郴鐨勫寘瑁呯被鍨?   涓嶅彲鑳介€氳繃杩愯鏈?checkcast 杞崲锛宩avac 鍦ㄧ紪璇戞湡鐩存帴鎷掔粷銆?*/
static int reference_cast_possible(const Sema *S, const char *src, const char *dst) {
    if (!src || !dst) return 1;
    if (class_name_is_sub(S, src, dst) || class_name_is_sub(S, dst, src))
        return 1;
    if (exact_wrapper_name(src) || exact_wrapper_name(dst))
        return 0;
    return 1;
}

/* 瀹氫箟鍦ㄦ硾鍨?Signature 瑙ｆ瀽杈呭姪鍑芥暟涔嬪悗锛涜繑鍥?-1 琛ㄧず娌℃湁鍙傛暟鍖栫鍚嶅彲鍒ゅ畾锛?   0/1 鍒嗗埆琛ㄧず鏄庣‘涓嶅吋瀹?鍏煎銆?*/
static int generic_parameterized_assignable(const Sema *S,
                                            const char *dst_sig,
                                            const char *src_sig);

/* 鎶?raw/鍙傛暟鍖栧瓙绫绘部缁ф壙閾炬槧灏勫埌鐩爣娉涘瀷鐖剁被鍨嬪悗姣旇緝瀹炲弬銆?*/
static int generic_view_assignable(const Sema *S, const char *dst_sig,
                                   const char *src_owner,
                                   const char *src_sig);

/* 璧嬪€煎吋瀹规€э紙JLS 5.2 鐨勭畝鍖栫増锛夛細绐勬暣鏁板悓鏍堝垎绫讳簰閫氾紝鏀寔鏁板€煎鍖栵紱寮曠敤鎸夊瓙绫诲叧绯汇€?*/
static int lenient_generic_erasure_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *v = getenv("CSGC_LENIENT_GENERICS");
        enabled = (v && v[0] && v[0] != '0') ? 1 : 0;
    }
    return enabled;
}

static int ty_assignable(const Sema *S, AstTypeRef dst, AstTypeRef src) {
    /* JLS 瑁呯涓婁笅鏂囷細鍘熷绫诲瀷鍙绠卞埌绮剧‘鍖呰绫诲瀷锛屾垨瑁呯鍚庡鍖栧埌
       Number/Serializable/Object锛沬nt鈫抣ong鈫扡ong 杩欑被瀹藉寲鍚庤绠变篃鍦ㄦ鍒ゅ畾銆?*/
    if (boxed_internal_name(src) && is_box_target(S, dst, src)) return 1;

    /* 鎷嗙涓婁笅鏂囷細绮剧‘鍖呰绫诲瀷鍙浆瀵瑰簲鍘熷绫诲瀷锛屽苟鍏佽鍚庣画鍘熷瀹藉寲銆?       蹇呴』鍏堜簬 boolean/int 鍚屾Ы闅旂锛屽惁鍒?Boolean鈫抌oolean 浼氳鎻愬墠鎷掔粷銆?*/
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

    /* boolean 涓?int 铏藉叡浜?JVM int 妲斤紝浣嗘簮鐮佽祴鍊?杩斿洖/瀛楁鍐欏叆涓嶈兘闅愬紡浜掗€氥€?       鏁扮粍鍏冪礌閫掑綊涔熶細缁忚繃杩欓噷锛屽洜姝?boolean[] 涓?int[] 鍚屾牱涓嶄細琚綋浣滃崗鍙樸€?*/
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
    /* JLS 5.1.6 未检查转换：原始类型可赋给其参数化超类型（如 raw Page ->
       IPage<SysMessageVO>），运行时由擦除与 checkcast 保证。 */
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT &&
        dst.cls && src.cls && dst.sig && strchr(dst.sig, '<') &&
        (!src.sig || (src.sig[0] == 'L' && !strchr(src.sig, '<'))) &&
        class_name_is_sub(S, src.cls, dst.cls))
        return 1;
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT &&
        dst.sig && src.cls) {
        int generic = generic_view_assignable(S, dst.sig, src.cls, src.sig);
        if (generic > 0) return 1;
        if (generic == 0 && !lenient_generic_erasure_enabled()) return 0;
        /* In lenient mode an unresolved/invariant generic view falls through to
           the erasure class check below; JVM descriptors do not retain type args. */
    }
    if (ty_same(dst, src)) return 1;
    /* null 瀛楅潰閲忥紙bottom锛歄BJECT 涓?cls==NULL锛夊彲璧嬬粰浠绘剰寮曠敤绫诲瀷 */
    if (src.kind == AST_TY_OBJECT && !src.cls && is_ref_type(dst)) return 1;
    /* 浠绘剰寮曠敤锛堝惈鏁扮粍銆丼tring锛夊彲璧嬬粰 Object */
    if (is_java_object_type(dst) &&
        (is_ref_type(src) || (src.kind == AST_TY_OBJECT && !src.cls))) {
        return 1;
    }
    /* 鏁扮粍绫诲瀷鐩存帴瀹炵幇 Cloneable / java.io.Serializable銆?*/
    if (ast_ty_is_array(src) && array_interface_target(dst)) return 1;
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT) {
        if (class_name_is_sub(S, src.cls, dst.cls)) return 1;
        if (dst.cls && src.cls &&
            (strcmp(dst.cls, "java/lang/Throwable") == 0 ||
             strcmp(dst.cls, "Throwable") == 0 ||
             strcmp(dst.cls, "java/lang/Exception") == 0 ||
             strcmp(dst.cls, "Exception") == 0) &&
            is_missing_throwable_name(src.cls) &&
            strcmp(src.cls, dst.cls) != 0)
            return 1;
        return 0;
    }
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_STRING) {
        return class_name_is_sub(S, "java/lang/String", dst.cls);
    }
    if (dst.kind == AST_TY_STRING && src.kind == AST_TY_OBJECT && src.cls &&
        strcmp(src.cls, "java/lang/String") == 0)
        return 1;
    /* 寮曠敤鏁扮粍鍗忓彉锛歋[] 鈫?T[] 褰?S <: T */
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

/* JLS 5.3 璋冪敤涓婁笅鏂囩殑鍩烘湰绫诲瀷瀹藉寲鐭╅樀锛涜皟鐢ㄤ笂涓嬫枃涓嶅仛绐勫寲杞崲銆?   byte/short/char 铏界劧鍦?JVM 涓婂叡鐢?int 妲戒綅锛屼絾 byte鈫抍har銆乻hort鈫抍har
   骞朵笉鏄悎娉曠殑瀹藉寲杞崲銆?*/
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
    if (src.kind == AST_TY_BOOL) {
        if (dst.kind == AST_TY_BOOL) return 1;
        /* 调用上下文允许 boolean 装箱为 Boolean 及其超类型 */
        return dst.kind == AST_TY_OBJECT && dst.cls &&
               (strcmp(dst.cls, "java/lang/Boolean") == 0 ||
                strcmp(dst.cls, "java/lang/Object") == 0 ||
                strcmp(dst.cls, "java/io/Serializable") == 0 ||
                strcmp(dst.cls, "java/lang/Comparable") == 0);
    }
    if (dst.kind == AST_TY_BOOL) {
        return src.kind == AST_TY_OBJECT && src.cls &&
               strcmp(src.cls, "java/lang/Boolean") == 0;
    }
    if (numeric_category(dst) >= 0 && numeric_category(src) >= 0) {
        return invocation_numeric_allowed(dst, src);
    }
    if (ty_assignable(S, dst, src)) return 1;

    /* Generic inference can leave a chained call as LambdaQueryWrapper<Object>
       even when the target parameter is Wrapper<SysApiKey>.  JVM descriptors
       and checkcasts use erasures, so a real raw subtype is still a legal call.
       Keep the fallback limited to generic signatures and object types. */
    if (lenient_generic_erasure_enabled() &&
        dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT &&
        dst.cls && src.cls &&
        ((dst.sig && strchr(dst.sig, '<')) ||
         (src.sig && strchr(src.sig, '<'))) &&
        class_name_is_sub((Sema *)S, src.cls, dst.cls)) {
        if (getenv("CSGC_DEBUG_GENERIC_ERASURE")) {
            fprintf(stderr,
                    "GENERIC_ERASURE_FALLBACK dst=%s src=%s dstSig=%s srcSig=%s\n",
                    dst.cls, src.cls, dst.sig ? dst.sig : "-",
                    src.sig ? src.sig : "-");
        }
        return 1;
    }

    /* Lenient inference may bind a generic type variable to an outer cast
       target while the argument static type is a supertype.  The source cast
       makes narrowing intended; codegen emits checkcast and the JVM performs
       the runtime validity check. */
    if (lenient_generic_erasure_enabled() &&
        dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT &&
        dst.cls && src.cls &&
        (class_name_is_sub((Sema *)S, src.cls, dst.cls) ||
         class_name_is_sub((Sema *)S, dst.cls, src.cls))) {
        return 1;
    }
    return 0;
}

/* 鏁扮粍浜岃繘鍒跺悕锛圼I / [LFoo; / [[Ljava/lang/String; / [[[I 绛夛級鈫?AstTypeRef */
static AstTypeRef ast_ty_from_array_binary(Sema *S, const char *bin) {
    if (!bin || bin[0] != '[') return ast_ty_builtin(AST_TY_VOID);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'I' && !bin[4])
        return ast_ty_builtin(AST_TY_INT_ARRAY3);
    if (bin[1] == '[' && bin[2] == '[' && bin[3] == 'Z' && !bin[4])
        return ast_ty_builtin(AST_TY_BOOL_ARRAY3);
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
    if (bin[1] == '[' && bin[2] == 'Z' && !bin[3]) return ast_ty_builtin(AST_TY_BOOL_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'J' && !bin[3]) return ast_ty_builtin(AST_TY_LONG_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'F' && !bin[3]) return ast_ty_builtin(AST_TY_FLOAT_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'D' && !bin[3]) return ast_ty_builtin(AST_TY_DOUBLE_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'B' && !bin[3]) return ast_ty_builtin(AST_TY_BYTE_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'C' && !bin[3]) return ast_ty_builtin(AST_TY_CHAR_ARRAY2);
    if (bin[1] == '[' && bin[2] == 'S' && !bin[3]) return ast_ty_builtin(AST_TY_SHORT_ARRAY2);
    if (bin[1] == '[' && strncmp(bin + 2, "Ljava/lang/String;", 18) == 0 && !bin[20])
        return ast_ty_builtin(AST_TY_STRING_ARRAY2);
    if (bin[1] == 'I' && !bin[2]) return ast_ty_builtin(AST_TY_INT_ARRAY);
    if (bin[1] == 'Z' && !bin[2]) return ast_ty_builtin(AST_TY_BOOL_ARRAY);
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

/* AstTypeRef 鏁扮粍 鈫?JVM 鏁扮粍鎻忚堪绗︼紙[I / [LL...; / [[Ljava/lang/String; 绛夛級銆?*/
static int ast_array_descriptor(AstTypeRef t, char *out, size_t cap) {
    int dims = 0;
    const char *prim = NULL;
    const char *cls = NULL;
    switch (t.kind) {
        case AST_TY_INT_ARRAY: dims = 1; prim = "I"; break;
        case AST_TY_BOOL_ARRAY: dims = 1; prim = "Z"; break;
        case AST_TY_BOOL_ARRAY2: dims = 2; prim = "Z"; break;
        case AST_TY_BOOL_ARRAY3: dims = 3; prim = "Z"; break;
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

/* 璁＄畻鏁扮粍涓€灞傜粍浠剁殑 lub 鎻忚堪绗︼細寮曠敤缁勪欢閫掑綊姹?lub锛涗袱涓粍浠惰嫢鏈韩
   鏄暟缁勶紝閫掑綊娌℃湁鏇村叿浣撴暟缁勮秴绫诲瀷鏃朵粛鍙妸缁勪欢閫€涓?Object锛涚粍浠舵槸
   鍘熷绫诲瀷涓斾笉鐩哥瓑鏃惰鏄庝笉瀛樺湪鍏叡鏁扮粍瓒呯被鍨嬶紝杩斿洖 -1銆?*/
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

/* 涓や釜鏁扮粍绫诲瀷鐨?lub 鎻忚堪绗︼紱-1 琛ㄧず闄?Object/Cloneable/Serializable 澶?   娌℃湁鍏叡鏁扮粍绫诲瀷锛堜緥濡?int[] 涓?long[]銆乮nt[][] 涓?int[]锛夈€?*/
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

/* 瀹屾暣寮曠敤 lub锛氬璞?瀛楃涓茶蛋鍏叡绫?鏋佸ぇ鐗瑰寲鎺ュ彛锛涙暟缁勬寜缁勪欢閫掑綊鏋勯€?   covariant 鏁扮粍绫诲瀷锛屾棤娉曞舰鎴愬叕鍏辨暟缁勭被鍨嬫椂鍥為€€ java/lang/Object銆?*/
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

/* 鎶婃簮鐮佺被鍨嬪悕瑙勮寖鎴愪簩杩涘埗绫诲悕锛屽啓鍏?*out锛坢alloc锛?*/
static int resolve_binary_type_name(Sema *S, const char *src, int line, int col,
                                    char **out) {
    const char *bin = NULL;
    if (!src) {
        fail_at(S, line, col, "missing type name");
        return -1;
    }
    /* 源形式 `Foo[]`：剥离尾部维度，归一化基础类型后再拼回二进制数组名 */
    size_t slen = strlen(src);
    if (slen > 2 && src[slen - 2] == '[' && src[slen - 1] == ']') {
        char *base = dup_text(src);
        if (!base) { fail_at(S, line, col, "out of memory"); return -1; }
        int dims = 0;
        size_t blen = slen;
        while (blen > 2 && base[blen - 2] == '[' && base[blen - 1] == ']') {
            blen -= 2;
            dims++;
        }
        base[blen] = 0;
        char *base_bin = NULL;
        if (resolve_binary_type_name(S, base, line, col, &base_bin) != 0) {
            free(base);
            return -1;
        }
        free(base);
        char pfx[32];
        const char *comp = NULL;
        if (strcmp(base_bin, "int") == 0) comp = "I";
        else if (strcmp(base_bin, "long") == 0) comp = "J";
        else if (strcmp(base_bin, "boolean") == 0) comp = "Z";
        else if (strcmp(base_bin, "byte") == 0) comp = "B";
        else if (strcmp(base_bin, "short") == 0) comp = "S";
        else if (strcmp(base_bin, "char") == 0) comp = "C";
        else if (strcmp(base_bin, "float") == 0) comp = "F";
        else if (strcmp(base_bin, "double") == 0) comp = "D";
        if (!comp) {
            size_t l = strlen(base_bin);
            size_t cap = (size_t)dims + l + 4;
            char *full = malloc(cap);
            if (!full) { free(base_bin); fail_at(S, line, col, "out of memory"); return -1; }
            pfx[0] = 0;
            for (int i = 0; i < dims; i++) strcat(pfx, "[");
            if (base_bin[0] == '[')
                snprintf(full, cap, "%s%s", pfx, base_bin);
            else
                snprintf(full, cap, "%sL%s;", pfx, base_bin);
            free(base_bin);
            *out = full;
            return 0;
        }
        size_t cap = (size_t)dims + 2;
        char *full = malloc(cap);
        if (!full) { free(base_bin); fail_at(S, line, col, "out of memory"); return -1; }
        full[0] = 0;
        for (int i = 0; i < dims; i++) strcat(full, "[");
        strcat(full, comp);
        free(base_bin);
        *out = full;
        return 0;
    }
    /* 鏁扮粍锛歱arser 宸插啓鎴?JVM 浜岃繘鍒跺悕 */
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

/* ---------- 浣滅敤鍩?---------- */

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

/* 鍦?lambda 鐨勬崟鑾疯〃閲岀櫥璁颁竴椤癸紱鍚屽悕鍙涓€娆°€傝繑鍥?0 鎴愬姛銆?*/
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

/* 鐧昏涓€澶勫灞€閮ㄧ殑鎹曡幏锛屾柟娉?resolve 缁撴潫鍚庡啀瀵圭収璧嬪€煎仛 effectively final銆?*/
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
        /* 方法引用在创建点立即求值接收者/捕获值，JLS 不要求被引用的局部变量
           是 final 或 effectively final；该限制只适用于延迟执行的 lambda 体。 */
        if (c->site && c->site->kind == AST_EX_METHOD_REF) continue;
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

/* 鍚嶅瓧瑙ｆ瀽鍒板眬閮ㄦЫ idx 鍚庯紝鎶婂畠璁拌繘鎵€鏈夈€岀湅涓嶅埌璇ユЫ銆嶇殑澶栧洿 lambda銆?   idx 灞炰簬鏌愪竴灞?lambda 鐨勫舰鍙傛椂锛屾洿澶栧眰涓嶉渶瑕佹崟鑾峰畠銆?*/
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

/* 闅愬紡浣跨敤 this锛堝疄渚嬪瓧娈点€佸疄渚嬫柟娉曘€乻uper锛夛細璁拌繘 lambda 鎹曡幏琛ㄣ€?*/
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
    l->names[l->count] = (char *)name; /* 鍊熺敤 AST 涓殑鍚嶅瓧锛屼笉璐熻矗閲婃斁 */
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
    /* S->scratch 鐨勭敓鍛藉懆鏈熷欢缁埌 lower 缁撴潫锛涙垚鍔熸椂绉讳氦 AstProgram锛?       澶辫触鏃剁敱 sema_analyze 缁熶竴閲婃斁銆?*/
}

/* ---------- 鎴愬憳鏌ユ壘锛堢被缁ф壙閾?+ 鎺ュ彛鍥撅級 ---------- */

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
    /* 鎺ュ彛甯搁噺锛坧ublic static final锛変細琚疄鐜扮被缁ф壙锛圝LS 8.5锛?*/
    for (int k = 0; k < info->iface_count; k++) {
        if (field_lookup_walk(S, info->ifaces[k], name, out, depth + 1)) return 1;
    }
    return 0;
}

/* 瀛楁鏌ユ壘锛氭湰绫?鈫?鐖剁被閾?鈫?鐖舵帴鍙ｅ浘 */
static int field_lookup(const Sema *S, const char *cls_name, const char *name,
                        FieldRef *out) {
    return field_lookup_walk(S, class_index(S, cls_name), name, out, 0);
}

/* JLS 甯搁噺鍙橀噺鐨勬暣鏁?long/boolean 瀛愰泦锛歴tatic final 瀛楁锛屼笖澹版槑鍒濆鍖栧紡
   鏈韩鏄紪璇戞湡甯搁噺琛ㄨ揪寮忋€傛眰鍊肩粨鏋滄寜 AstField 鎸囬拡缂撳瓨锛屽苟鎷︽埅寰幆甯搁噺寮曠敤銆?*/
static int external_static_const_value(Sema *S, const char *owner,
                                       const char *name, ConstValue *out);

static int static_field_const_value(Sema *S, const char *owner,
                                    const char *name, ConstValue *out) {
    FieldRef fr;
    int idx = -1;
    ConstValue cv;
    int ok;
    ConstKind stored;

    if (!owner || !name || !out) return 0;
    if (!field_lookup(S, owner, name, &fr))
        return external_static_const_value(S, owner, name, out);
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
        return 0; /* 姹傚€间腑锛堝惊鐜級鎴栧凡鍒ゅ畾涓洪潪甯搁噺 */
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

    /* 瀛楁鍒濆鍖栧紡涓殑绠€鍗曞悕鎸夊０鏄庣被瑙ｆ瀽锛岃€屼笉鏄Е鍙戞煡璇㈢殑瀛愮被銆?*/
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

/* final 瀛楁鍐欐鏌ワ紙JLS 8.3.1.2 / 8.8 / 12.4.2 / 12.5锛夛細
   - static final 鍙兘鍦?<clinit>锛堟湰瀹炵幇鍗冲０鏄庡鍒濆鍖栵級閲岃祴鍊硷紱
   - 瀹炰緥 final 鍙兘鍦ㄣ€屽０鏄庤瀛楁鐨勭被銆嶈嚜宸辩殑鏋勯€犲櫒閲岃祴鍊硷紙瀛愮被涓嶈兘鍐?     鐖剁被鐨?final锛宻uper 鏋勯€犲櫒宸茬粡璧嬭繃锛夛紱
   - 澹版槑澶勫凡鏈夊垵濮嬪寲琛ㄨ揪寮忋€佹垨鏈柟娉曞凡璧嬭繃涓€娆★紝閮界畻浜屾璧嬪€笺€?   鏈伐绋嬫病鏈夌敤鎴峰彲鍐欑殑 <clinit>/瀹炰緥鍒濆鍖栧潡锛沚lank final銆屾瘡涓瀯閫犲櫒
   蹇呴』璧嬪€笺€嶇殑纭畾璧嬪€煎垎鏋愭湭鍋氾紝鏈祴鍊兼椂淇濇寔榛樿闆跺€硷紙瑙?README 宸紓锛夈€?*/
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

/* 鏂规硶閲嶈浇閫夋嫨鍓嶏紝鏉′欢琛ㄨ揪寮忓厛淇濈暀涓?poly锛氬叾鐙珛 lub 鍙兘涓嶆槸璋冪敤鐩爣锛?   渚嬪涓や釜瀹炵幇绫诲叡鍚屽疄鐜扮洰鏍囨帴鍙ｏ紝浣嗚嚜鐒跺叕鍏辩埗绫绘槸鍙︿竴涓被鍨嬨€?*/
static int is_deferred_cond_arg(const AstExpr *e) {
    return e && e->kind == AST_EX_COND && e->ty.kind == AST_TY_VOID;
}

/* ---------- P2 边界：重载候选里未定目标类型的 lambda/方法引用 ----------
   选择重载时，poly 实参（lambda/方法引用，ty 尚为 VOID）不能对任意形参都算适用：
   javac 要求形参类型是函数式接口，且 lambda 形参数与 SAM 形参数一致。
   这里只做「能否成为候选」的快速判定，真正的目标绑定/错误诊断仍在选定方法后的
   check_args_against 里完成。读不到外部类时保持宽松（-2）。 */
static int sam_collect(Sema *S, int ci, const AstMethod **out, int *count,
                       int cap, int depth);

static int sam_desc_is_object_sig(const char *n, const char *d) {
    if (!n || !d) return 0;
    if (!strcmp(n, "toString") && !strcmp(d, "()Ljava/lang/String;")) return 1;
    if (!strcmp(n, "hashCode") && !strcmp(d, "()I")) return 1;
    if (!strcmp(n, "equals") && !strcmp(d, "(Ljava/lang/Object;)Z")) return 1;
    return 0;
}

static int sam_desc_arity(const char *d) {
    if (!d || d[0] != '(') return 0;
    int n = 0;
    const char *p = d + 1;
    while (*p && *p != ')') {
        while (*p == '[') p++;
        if (*p == 'L') {
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
        } else if (*p) {
            p++;
        }
        n++;
    }
    return n;
}

typedef struct {
    char name[64];
    char desc[192];
} SamShape;

/* 接口里声明的 default/private 等非抽象实例方法：会覆盖父接口同名同描述符的抽象方法，
   收集 SAM 方法时必须据此过滤父接口方法（如 ThrowingSupplier<T> 的 default get() 覆盖
   Supplier<T>.get()）。 */
typedef struct {
    char name[64];
    char desc[1024]; /* 外部接口类的 Signature 可能很长，避免截断 descriptors */
} ConcreteSig;

static int cf_collect_concrete_sigs(const ClassFile *cf, ConcreteSig *out,
                                    int max) {
    int n = 0;
    for (uint16_t i = 0; i < cf->methods_count && n < max; i++) {
        const MethodInfo *mi = &cf->methods[i];
        if (mi->access_flags & ACC_ABSTRACT) continue;
        if (mi->access_flags & ACC_STATIC) continue;
        const char *mn = cf_utf8(cf, mi->name_index);
        const char *md = cf_utf8(cf, mi->desc_index);
        if (!mn || !md || mn[0] == '<') continue;
        snprintf(out[n].name, sizeof(out[n].name), "%s", mn);
        snprintf(out[n].desc, sizeof(out[n].desc), "%s", md);
        n++;
    }
    return n;
}

static int concrete_sig_matches(const ConcreteSig *cs, int n,
                                const char *name, const char *desc) {
    for (int i = 0; i < n; i++) {
        if (strcmp(cs[i].name, name) == 0 && strcmp(cs[i].desc, desc) == 0)
            return 1;
    }
    return 0;
}

static void ext_sam_shape_walk(const Sema *S, const char *cls, SamShape *out,
                               int *count, int max, int depth) {
    if (!cls || !cls[0] || depth > 16) return;
    /* 外部 SAM 形状遍历：Symtab 缓存（同一外部类至多解析一次） */
    const ClassFile *cf = symtab_external_cf(cls, S->classpath);
    if (!cf) return;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        if (!(mi->access_flags & ACC_ABSTRACT)) continue;
        if (mi->access_flags & ACC_STATIC) continue;
        const char *mn = cf_utf8(cf, mi->name_index);
        const char *md = cf_utf8(cf, mi->desc_index);
        if (!mn || !md || sam_desc_is_object_sig(mn, md)) continue;
        int dup = 0;
        for (int k = 0; k < *count; k++) {
            if (!strcmp(out[k].name, mn) && !strcmp(out[k].desc, md)) {
                dup = 1;
                break;
            }
        }
        if (!dup && *count < max) {
            snprintf(out[*count].name, sizeof(out[*count].name), "%s", mn);
            snprintf(out[*count].desc, sizeof(out[*count].desc), "%s", md);
            (*count)++;
        }
    }
    int base_count = *count;
    ConcreteSig concrete[32];
    int nconcrete = cf_collect_concrete_sigs(cf, concrete, 32);
    char sup[256];
    sup[0] = 0;
    if (cf->super_class && cf->super_class < cf->cp_count) {
        const char *sn = cf_utf8(cf, cf->cp[cf->super_class].u.class_ref.name_index);
        if (sn) snprintf(sup, sizeof(sup), "%s", sn);
    }
    int ic = cf->interfaces_count;
    char (*inames)[256] = NULL;
    if (ic > 0) {
        inames = calloc((size_t)ic, sizeof(*inames));
        if (inames) {
            for (int k = 0; k < ic; k++) {
                const char *in = NULL;
                uint16_t idx = cf->interfaces[k];
                if (idx && idx < cf->cp_count && cf->cp[idx].tag == 7)
                    in = cf_utf8(cf, cf->cp[idx].u.class_ref.name_index);
                if (in) snprintf(inames[k], sizeof(inames[k]), "%s", in);
                else inames[k][0] = 0;
            }
        } else {
            ic = 0;
        }
    }
    if (sup[0] && strcmp(sup, cls) != 0)
        ext_sam_shape_walk(S, sup, out, count, max, depth + 1);
    for (int k = 0; k < ic; k++) {
        if (inames[k][0] && strcmp(inames[k], cls) != 0)
            ext_sam_shape_walk(S, inames[k], out, count, max, depth + 1);
    }
    free(inames);
    if (nconcrete > 0 && *count > base_count) {
        int w = base_count;
        for (int k = base_count; k < *count; k++) {
            if (concrete_sig_matches(concrete, nconcrete, out[k].name,
                                     out[k].desc))
                continue;
            if (w != k) out[w] = out[k];
            w++;
        }
        *count = w;
    }
}

/* 返回 SAM 形参数（>=0）；-1=确定不是函数式接口；-2=无法判定（读不到类）。 */
static int poly_target_sam_arity(const Sema *S, const char *cls) {
    if (!cls || !cls[0]) return -1;
    int ci = class_index(S, cls);
    if (ci >= 0) {
        if (!class_is_interface(S, ci)) return -1;
        const AstMethod *sams[4];
        int n = 0;
        if (sam_collect((Sema *)S, ci, sams, &n, 4, 0) != 0) return -2;
        if (n != 1) return -1;
        return sams[0]->param_count;
    }
    const ClassFile *cf = symtab_external_cf(cls, S->classpath);
    if (!cf) return -2;
    int is_iface = (cf->access_flags & ACC_INTERFACE) ? 1 : 0;
    if (!is_iface) return -1;
    SamShape sigs[8];
    int n = 0;
    ext_sam_shape_walk(S, cls, sigs, &n, 8, 0);
    if (n != 1) return -1;
    return sam_desc_arity(sigs[0].desc);
}

/* 目标函数式接口 SAM 的返回类型是否为 void；-1 表示无法判定。 */
static int poly_target_sam_is_void(const Sema *S, const char *cls) {
    if (!cls || !cls[0]) return -1;
    int ci = class_index(S, cls);
    if (ci >= 0) {
        if (!class_is_interface(S, ci)) return -1;
        const AstMethod *sams[4];
        int n = 0;
        if (sam_collect((Sema *)S, ci, sams, &n, 4, 0) != 0) return -1;
        if (n != 1) return -1;
        return sams[0]->return_type.kind == AST_TY_VOID;
    }
    const ClassFile *cf = symtab_external_cf(cls, S->classpath);
    if (!cf) return -1;
    int is_iface = (cf->access_flags & ACC_INTERFACE) ? 1 : 0;
    if (!is_iface) return -1;
    SamShape sigs[8];
    int n = 0;
    ext_sam_shape_walk(S, cls, sigs, &n, 8, 0);
    if (n != 1) return -1;
    const char *rp = strrchr(sigs[0].desc, ')');
    if (!rp) return -1;
    return rp[1] == 'V';
}

static int block_always_returns(const AstBlock *b);
static int block_always_abrupt(const AstBlock *b);
static int poly_mref_unbound_ok(Sema *S, AstTypeRef dst, const AstExpr *arg);
static int mref_unbound_receiver_ok(const Sema *S, AstTypeRef owner_ty,
                                    AstTypeRef sam0);

static int lambda_is_stmt_expr(const AstExpr *e) {
    if (!e) return 0;
    return e->kind == AST_EX_CALL || e->kind == AST_EX_ASSIGN ||
           e->kind == AST_EX_INCDEC || e->kind == AST_EX_NEW_OBJECT;
}

/* 未定目标的 lambda/方法引用作为重载候选实参：形参须为函数式接口，
   lambda 形参数还要与 SAM 一致（诊断由选定后的目标绑定负责）。
   另外按 JLS 15.27.2 区分 void 兼容 / 值兼容：块体含 return expr 只能配
   非 void SAM；void 目标要求语句表达式或 block 内无值 return。 */
static int method_ref_arity_matches(const Sema *S, const char *iface_cls,
                                    const AstExpr *arg, int arity) {
    if (!arg || arg->kind != AST_EX_METHOD_REF) return 1;
    int bound = !arg->u.method_ref.is_type;
    const AstClass *cl = NULL;
    if (bound) {
        const AstExpr *recv = arg->u.method_ref.receiver;
        if (recv && recv->kind == AST_EX_NAME && recv->u.name.name &&
            strcmp(recv->u.name.name, "this") == 0)
            cl = S->cls;
    } else if (arg->u.method_ref.type_name) {
        int ci = class_index((Sema *)(void *)S, arg->u.method_ref.type_name);
        if (ci >= 0) cl = S->classes[ci].decl;
    }
    if (!cl) return 1;
    if (arg->u.method_ref.is_ctor) {
        int has_any_ctor = 0;
        for (int i = 0; i < cl->method_count; i++) {
            const AstMethod *m = &cl->methods[i];
            if (!m->is_ctor) continue;
            has_any_ctor = 1;
            if (m->param_count == arity) return 1;
        }
        return has_any_ctor ? 0 : (arity == 0);
    }
    if (!arg->u.method_ref.name) return 1;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (m->is_ctor || !m->name || strcmp(m->name, arg->u.method_ref.name) != 0)
            continue;
        int need = m->param_count + ((!bound && !m->is_static) ? 1 : 0);
        if (need == arity) return 1;
    }
    (void)iface_cls;
    return 0;
}

static int poly_lookup_compatible(const Sema *S, AstTypeRef dst,
                                  const AstExpr *arg) {
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "POLY_ENTER dstkind=%d dstcls=%s argkind=%d argty=%d\n",
                (int)dst.kind, dst.cls ? dst.cls : "-", arg ? (int)arg->kind : -1,
                arg ? (int)arg->ty.kind : -1);
    if (!is_poly_expr(arg) || arg->ty.kind != AST_TY_VOID) return 1;
    if (dst.kind != AST_TY_OBJECT || !dst.cls) return 0;
    /* 泛型签名里擦除为 Object 的类型变量形参（如 Wrapper.in(R, Object...)）
       可接收 lambda/方法引用；具体函数式接口在选中方法后按接收者视图代入。 */
    if (dst.sig && dst.sig[0] == 'T') return 1;
    int arity = poly_target_sam_arity(S, dst.cls);
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "POLY_CHK dst=%s kind=%d arity=%d argkind=%d tykind=%d\n",
                dst.cls, (int)dst.kind, arity, (int)arg->kind, (int)arg->ty.kind);
    (void)arg;
    if (arg->kind == AST_EX_METHOD_REF &&
        !method_ref_arity_matches(S, dst.cls, arg, arity))
        return 0;
    if (arg->kind == AST_EX_METHOD_REF && arg->u.method_ref.is_type &&
        arg->u.method_ref.type_name && class_index((Sema *)S, dst.cls) < 0 &&
        !poly_mref_unbound_ok((Sema *)(uintptr_t)S, dst, arg))
        return 0;
    if (arity == -2) return 1;
    if (arity < 0) return 0;
    if (arg->kind == AST_EX_LAMBDA && arg->u.lambda.param_count != arity)
        return 0;
    if (arg->kind == AST_EX_LAMBDA) {
        int sam_void = poly_target_sam_is_void(S, dst.cls);
        if (sam_void >= 0) {
            const AstExpr *lam = arg;
            int value_ret = 0;
            int enters = lam->u.lambda.expr_body ? 0 : 1;
            if (lam->u.lambda.expr_body) {
                value_ret = 1;
            } else {
                for (int bi = 0; bi < lam->u.lambda.body_count; bi++) {
                    const AstStmt *st = &lam->u.lambda.body_items[bi];
                    if (st->kind == AST_ST_RETURN && st->expr) {
                        value_ret = 1;
                        break;
                    }
                }
            }
            if (sam_void) {
                if (lam->u.lambda.expr_body) {
                    if (lam->u.lambda.body_count == 1 &&
                        lam->u.lambda.body_items[0].kind == AST_ST_RETURN &&
                        !lambda_is_stmt_expr(
                            lam->u.lambda.body_items[0].expr))
                        return 0;
                } else if (value_ret) {
                    return 0;
                }
                (void)enters;
            } else {
                if (!lam->u.lambda.expr_body && !value_ret) {
                    AstBlock blk;
                    blk.items = lam->u.lambda.body_items;
                    blk.count = lam->u.lambda.body_count;
                    if (!block_always_returns(&blk)) return 0;
                }
            }
        }
    }
    return 1;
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
    /* 鍒嗘敮鍐呬粛鏄湭缁欏畾鐩爣鐨?lambda/鏂规硶寮曠敤/宓屽鏉′欢鏃讹紝娌跨敤 poly 鐨勪箰瑙傜瓥鐣ワ紝
       閫夊畾澶栧眰鏂规硶鍚庡啀鍋氬畬鏁存鏌ャ€?*/
    if (branch->ty.kind == AST_TY_VOID) return 1;
    return invocation_arg_compatible(S, dst, branch->ty);
}

static int cond_branches_applicable(const Sema *S, AstTypeRef dst,
                                    const AstExpr *e) {
    if (!e || e->kind != AST_EX_COND) return 0;
    return prepared_cond_branch_applicable(S, dst, e->u.cond.then_expr) &&
           prepared_cond_branch_applicable(S, dst, e->u.cond.else_expr);
}

/* 瀹炲弬鑳藉惁绮剧‘鍖归厤褰㈠弬琛紙涓暟鐩稿悓锛泇arargs 鏈弬鍙负鏁扮粍鏁翠綋浼犲叆锛?*/
/* 方法签名文本中是否把方法自身声明的类型变量用于该形参类型。 */
static int method_param_has_formal_var(const AstMethod *m, const char *sig) {
    if (!m || !m->generic_sig || !sig || m->generic_sig[0] != '<') return 0;
    const char *p = m->generic_sig + 1;
    while (*p && *p != '>') {
        if (!(isalpha((unsigned char)*p) || *p == '_' || *p == '$')) {
            p++;
            continue;
        }
        const char *ns = p;
        while (isalnum((unsigned char)*p) || *p == '_' || *p == '$') p++;
        if (*p != ':') continue;
        size_t n = (size_t)(p - ns);
        if (n > 0 && n < 64) {
            char needle[80];
            needle[0] = 'T';
            memcpy(needle + 1, ns, n);
            needle[n + 1] = ';';
            needle[n + 2] = 0;
            if (strstr(sig, needle)) return 1;
        }
    }
    return 0;
}

/* 泛型方法的重载适用性：形参签名含方法自身类型变量时，实参只需与原始
   外层类型兼容（具体绑定留给选中后的 local_generic_apply_method 校验）。 */
static int method_param_var_applicable(const Sema *S, const AstMethod *m,
                                       AstTypeRef dst, AstTypeRef src) {
    if (!dst.sig || !method_param_has_formal_var(m, dst.sig)) return 0;
    if (dst.kind == AST_TY_OBJECT && dst.cls) {
        if (src.kind == AST_TY_OBJECT && src.cls)
            return class_name_is_sub(S, src.cls, dst.cls);
        if (src.kind == AST_TY_STRING)
            return class_name_is_sub(S, "java/lang/String", dst.cls);
    }
    return 0;
}

/* 类级类型变量（如构造器形参 Class<E> 中的 E）在重载选择阶段尚未代入；
   按擦除类型比较，具体绑定留给选中后的 check_args_against/local_generic 流程。 */
static int sig_var_declared_in_method(const AstMethod *m, const char *ns,
                                      size_t n) {
    if (!m || !m->generic_sig || m->generic_sig[0] != '<') return 0;
    const char *p = m->generic_sig + 1;
    while (*p && *p != '>') {
        if (isalpha((unsigned char)*p) || *p == '_' || *p == '$') {
            const char *s = p;
            while (isalnum((unsigned char)*p) || *p == '_' || *p == '$') p++;
            if (*p == ':' && (size_t)(p - s) == n &&
                memcmp(s, ns, n) == 0)
                return 1;
        } else {
            p++;
        }
    }
    return 0;
}

static int type_sig_has_class_var(const AstMethod *m, const char *sig) {
    if (!sig) return 0;
    for (const char *p = sig; *p; p++) {
        if (*p != 'T') continue;
        char prev = p == sig ? '<' : p[-1];
        if (!(prev == '<' || prev == ';' || prev == '[' || prev == '+' ||
              prev == '-' || prev == '(' || prev == ')'))
            continue;
        const char *ns = p + 1;
        const char *q = ns;
        while (isalnum((unsigned char)*q) || *q == '_' || *q == '$') q++;
        if (q > ns && *q == ';' &&
            !sig_var_declared_in_method(m, ns, (size_t)(q - ns)))
            return 1;
    }
    return 0;
}

static int method_param_class_var_applicable(const Sema *S, const AstMethod *m,
                                             AstTypeRef dst, AstTypeRef src) {
    if (!type_sig_has_class_var(m, dst.sig)) return 0;
    if (dst.kind == AST_TY_OBJECT && dst.cls) {
        if (src.kind == AST_TY_OBJECT && src.cls)
            return class_name_is_sub(S, src.cls, dst.cls);
        if (src.kind == AST_TY_STRING)
            return class_name_is_sub(S, "java/lang/String", dst.cls);
    }
    return 0;
}

static int params_applicable(const Sema *S, const AstMethod *m, AstExpr **args,
                             int argc);
static int retype_external_call_with_expected(Sema *S, AstExpr *call,
                                              AstTypeRef expected, AstTypeRef *out);
static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

static int params_applicable(const Sema *S, const AstMethod *m, AstExpr **args,
                             int argc) {
    if (m->param_count != argc) return 0;
    if (getenv("CSGC_DEBUG_ARGS") && argc > 1 && args[1] && args[1]->kind == AST_EX_METHOD_REF)
        fprintf(stderr, "PARAMS_APP pc=%d argc=%d poly1=%d ty1=%d dstk=%d dstc=%s\n",
                m->param_count, argc, argc > 1 ? is_poly_expr(args[1]) : -1,
                argc > 1 ? (int)args[1]->ty.kind : -1,
                argc > 1 ? (int)m->params[1].type.kind : -1,
                argc > 1 && m->params[1].type.cls ? m->params[1].type.cls : "-");
    for (int i = 0; i < argc; i++) {
        if (!args[i]) return 0;
        /* 灏氭湭纭畾鐩爣绫诲瀷鐨?lambda / 鏂规硶寮曠敤锛氬厛鎸夈€屽彲閫傜敤銆嶅鐞嗭紝
           閫夊畾鏂规硶鍚庣敱 check_args_against 鐢ㄥ舰鍙傜被鍨嬭ˉ鍏?*/
        if (is_poly_expr(args[i]) && args[i]->ty.kind == AST_TY_VOID) {
            if (!poly_lookup_compatible(S, m->params[i].type, args[i])) return 0;
            continue;
        }
        if (is_deferred_cond_arg(args[i])) {
            if (!cond_branches_applicable(S, m->params[i].type, args[i])) return 0;
            continue;
        }
        if (!invocation_arg_compatible(S, m->params[i].type, args[i]->ty) &&
            !method_param_var_applicable(S, m, m->params[i].type, args[i]->ty) &&
            !method_param_class_var_applicable(S, m, m->params[i].type, args[i]->ty)) {
            /* 目标类型驱动泛型调用实参推断（如 apply(Collections.emptyList())）。 */
            AstTypeRef got;
            sema_trial_suppress++;
            int rtok = args[i] && args[i]->kind == AST_EX_CALL &&
                       retype_external_call_with_expected(
                           (Sema *)S, args[i], m->params[i].type, &got);
            sema_trial_suppress--;
            if (S->failed) {
                ((Sema *)S)->failed = 0;
                rtok = 0;
            }
            if (rtok &&
                invocation_arg_compatible(S, m->params[i].type, got)) {
                args[i]->ty = got;
                continue;
            }
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "PARAMS_FAIL i=%d dst(k=%d cls=%s sig=%s) src(k=%d cls=%s sig=%s)\n",
                        i, (int)m->params[i].type.kind,
                        m->params[i].type.cls ? m->params[i].type.cls : "-",
                        m->params[i].type.sig ? m->params[i].type.sig : "-",
                        (int)args[i]->ty.kind,
                        args[i]->ty.cls ? args[i]->ty.cls : "-",
                        args[i]->ty.sig ? args[i]->ty.sig : "-");
            return 0;
        }
    }
    return 1;
}

/* varargs 鎵撳寘閫傜敤锛氬浐瀹氬墠缂€ + 灏鹃儴鍏冪礌鍙祴缁欑粍浠剁被鍨嬶紙绮剧‘鏁扮粍鍖归厤涓嶇畻鎵撳寘锛?*/
static int params_applicable_varargs_pack(const Sema *S, const AstMethod *m,
                                          AstExpr **args, int argc) {
    if (!m->is_varargs || m->param_count < 1) return 0;
    int fixed = m->param_count - 1;
    if (argc < fixed) return 0;
    for (int i = 0; i < fixed; i++) {
        if (!args[i]) return 0;
        if (is_poly_expr(args[i])) {
            if (args[i]->ty.kind == AST_TY_VOID &&
                !poly_lookup_compatible(S, m->params[i].type, args[i]))
                return 0;
            continue;
        }
        if (is_deferred_cond_arg(args[i])) {
            if (!cond_branches_applicable(S, m->params[i].type, args[i])) return 0;
            continue;
        }
        if (!invocation_arg_compatible(S, m->params[i].type, args[i]->ty) &&
            !method_param_var_applicable(S, m, m->params[i].type, args[i]->ty) &&
            !method_param_class_var_applicable(S, m, m->params[i].type, args[i]->ty))
            return 0;
    }
    AstTypeRef arr = m->params[fixed].type;
    if (argc == m->param_count && args[fixed] &&
        invocation_arg_compatible(S, arr, args[fixed]->ty)) {
        return 0; /* 搴旂敱绮剧‘鍖归厤鍚冩帀 */
    }
    AstTypeRef elem = ast_ty_element(arr);
    if (elem.kind == AST_TY_VOID) return 0;
    for (int i = fixed; i < argc; i++) {
        if (!args[i]) return 0;
        if (is_poly_expr(args[i])) {
            if (args[i]->ty.kind == AST_TY_VOID &&
                !poly_lookup_compatible(S, elem, args[i]))
                return 0;
            continue;
        }
        if (is_deferred_cond_arg(args[i])) {
            if (!cond_branches_applicable(S, elem, args[i])) return 0;
            continue;
        }
        if (!invocation_arg_compatible(S, elem, args[i]->ty)) return 0;
    }
    return 1;
}

/* 鏂规硶鏌ユ壘锛氱簿纭€傜敤 > varargs 鎵撳寘 > 鍙傛暟涓暟鐩稿悓 > 浠呭悓鍚嶃€?   鍚岀被澶氫釜 LOOK_EXACT 鍊欓€夋椂鍙栧０鏄庨『搴忕涓€涓紙鏁欏绠€鍖栵紝涓嶅仛鏈€鍏蜂綋锛夈€?*/
enum { LOOK_EXACT = 0, LOOK_VARARGS = 1, LOOK_ARITY = 2, LOOK_ANY = 3 };

/* 绫诲瀷鍥句笂鐨勬繁搴︿紭鍏堟煡鎵撅細鍏堟湰绫诲瀷锛屽啀鐖剁被锛屾渶鍚庣埗鎺ュ彛銆?   涓?JVMS 5.4.3.3 / 5.4.3.4 鐨勯『搴忎竴鑷粹€斺€旂被灞傛浼樺厛浜庢帴鍙ｃ€?*/
/* 同类中多个同名重载都按擦除形参匹配时，用形参类型偏序选出更具体的那个。
   例如 append(Set<T>, T) 与 append(Set<T>, Collection<? extends T>)：
   Collection 是 Object 的子类型，选后者；泛型实例化后再做参数检查。 */
static int method_params_more_specific(const Sema *S, const AstMethod *cand,
                                       const AstMethod *best, AstExpr **args,
                                       int argc) {
    if (!cand || !best || cand->param_count != best->param_count) return 0;
    int better = 0;
    for (int i = 0; i < argc && i < cand->param_count; i++) {
        if (!args[i] || is_poly_expr(args[i])) continue;
        AstTypeRef ca = cand->params[i].type;
        AstTypeRef cb = best->params[i].type;
        if (ty_same(ca, cb)) continue;
        int a_to_b = ty_assignable(S, ca, cb);
        int b_to_a = ty_assignable(S, cb, ca);
        if (b_to_a && !a_to_b) better = 1;
        else if (a_to_b && !b_to_a) return 0;
    }
    return better;
}

static int lookup_walk(const Sema *S, int ci, const char *name, AstExpr **args,
                       int argc, int mode, MethodRef *out, int depth) {
    if (ci < 0 || depth > 32) return 0;
    const ClassInfo *info = &S->classes[ci];
    const AstClass *cl = info->decl;
    const AstMethod *best = NULL;
    const AstMethod *first_hit = NULL;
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
        if (getenv("CSGC_DEBUG_ARGS") && name && (!strcmp(name, "apply") || !strcmp(name, "bind")))
            fprintf(stderr,
                    "LOOK mode=%d cls=%s hit=%d m=%s pc=%d p1(k=%d cls=%s sig=%s)\n",
                    mode, cl->name ? cl->name : "?", hit, m->name ? m->name : "?",
                    m->param_count, m->param_count > 1 ? (int)m->params[1].type.kind : -1,
                    m->param_count > 1 && m->params[1].type.cls ? m->params[1].type.cls : "-",
                    m->param_count > 1 && m->params[1].type.sig ? m->params[1].type.sig : "-");
        if (hit) {
            if (!out) return 1;
            if (!first_hit) first_hit = m;
            /* 不可访问的重载不参与最具体方法比较；若没有任何可访问候选项，
               仍返回首个命中的方法，让调用处给出 private/protected 诊断。 */
            if (access_allowed(S, m->access, cl->name) &&
                (!best ||
                 method_params_more_specific(S, m, best, args, argc)))
                best = m;
        }
    }
    if (!best) best = first_hit;
    if (best) {
        out->method = best;
        out->owner = cl;
        return 1;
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

/* 娌?super 閾句笌鐖舵帴鍙ｅ浘鏌ュ悓鍚嶆柟娉曪紙JVMS 5.4.3.3 + 5.4.3.4锛夈€?*/
static int method_lookup(const Sema *S, const char *cls_name, const char *name,
                         AstExpr **args, int argc, MethodRef *out) {
    int ci = class_index(S, cls_name);
    if (ci < 0) return 0;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        if (lookup_walk(S, ci, name, args, argc, mode, out, 0)) return 1;
    }
    return 0;
}

/* 鏉炬暎 varargs 璋冪敤闇€瑕佹妸浠庢湯鍙傛暟璧风殑瀹炲弬鍖呰鎴愭暟缁勩€傜簿纭暟缁勫疄鍙備笉鎵撳寘銆?*/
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

/* 鍙湪鎺ュ彛鍥鹃噷鏌ユ柟娉曪細璧风偣鏄寚鍚嶇殑鎺ュ彛 I锛岃蛋鍒板畠鐨勭埗鎺ュ彛涓烘銆?   鎺ュ彛鐨?super 鎭掍负 -1锛屾墍浠?lookup_walk 澶╃劧鍙部鐖舵帴鍙ｅ浘璧般€?   鐢ㄤ簬 I.super.m() 鐨勬柟娉曡В鏋愶紙JLS 15.12.1锛夈€?*/
static int iface_method_lookup(const Sema *S, int ii, const char *name,
                               AstExpr **args, int argc, MethodRef *out) {
    if (ii < 0) return 0;
    for (int mode = LOOK_EXACT; mode <= LOOK_ANY; mode++) {
        if (lookup_walk(S, ii, name, args, argc, mode, out, 0)) return 1;
    }
    return 0;
}

/* 鏋勯€犲櫒涓嶅弬涓庣户鎵匡紙JLS 8.8锛夛細鍙湪鎸囧畾绫昏嚜宸辩殑 <init> 閲屾寫锛岄€夋嫨瑙勫垯鍚?method_lookup銆?*/
static int ctor_lookup(const Sema *S, const char *cls_name, AstExpr **args,
                       int argc, MethodRef *out) {
    int ci = class_index(S, cls_name);
    if (ci < 0) return 0;
    const AstClass *cl = S->classes[ci].decl;
    int fallback = -1;
    int best = -1, best_score = -1;
    int best_va = -1, best_va_score = -1;
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (!m->is_ctor) continue;
        int app_fixed = params_applicable(S, m, args, argc);
        int app_va = m->is_varargs ? params_applicable_varargs_pack(S, m, args, argc) : 0;
        if (getenv("CSGC_DEBUG_ARGS") && cls_name &&
            (strstr(cls_name, "IncludeExcludeEndpointFilter") || strstr(cls_name, "JX") || strstr(cls_name, "GitInfoContributor")))
            fprintf(stderr, "[CTOR-DBG] %s ctor#%d pc=%d va=%d fixed=%d pack=%d p0=%s/%s a0=%s/%s a1=%s/%s\n",
                    cls_name, i, m->param_count, m->is_varargs, app_fixed, app_va,
                    m->param_count > 0 && m->params[0].type.cls ? m->params[0].type.cls : "-",
                    m->param_count > 0 && m->params[0].type.sig ? m->params[0].type.sig : "-",
                    argc > 0 && args[0]->ty.cls ? args[0]->ty.cls : "-",
                    argc > 0 && args[0]->ty.sig ? args[0]->ty.sig : "-",
                    argc > 1 && args[1]->ty.cls ? args[1]->ty.cls : "-",
                    argc > 1 && args[1]->ty.sig ? args[1]->ty.sig : "-");
        if (params_applicable(S, m, args, argc)) {
            int score = 0;
            for (int ai = 0; ai < argc && ai < m->param_count; ai++) {
                if (!args[ai] || is_poly_expr(args[ai])) continue;
                if (ty_same(m->params[ai].type, args[ai]->ty))
                    score += 2;
                else if (ty_assignable(S, m->params[ai].type, args[ai]->ty))
                    score += 1;
            }
            if (score > best_score) {
                best_score = score;
                best = i;
            }
            continue;
        }
        if (m->is_varargs && m->param_count >= 1 &&
            params_applicable_varargs_pack(S, m, args, argc)) {
            int score = 0;
            int fixed = m->param_count - 1;
            AstTypeRef elem = ast_ty_element(m->params[fixed].type);
            for (int ai = 0; ai < argc; ai++) {
                if (!args[ai] || is_poly_expr(args[ai])) continue;
                AstTypeRef want = ai < fixed ? m->params[ai].type : elem;
                if (ty_same(want, args[ai]->ty))
                    score += 2;
                else if (ty_assignable(S, want, args[ai]->ty))
                    score += 1;
            }
            if (score > best_va_score) {
                best_va_score = score;
                best_va = i;
            }
            continue;
        }
        if (fallback < 0 || cl->methods[fallback].param_count != argc) {
            if (fallback < 0 || m->param_count == argc) fallback = i;
        }
    }
    if (best < 0 && best_va >= 0) best = best_va;
    if (best >= 0) {
        if (out) {
            out->method = &cl->methods[best];
            out->owner = cl;
        }
        return 1;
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

/* 璁颁笅涓€涓洿鎺ョ埗鎺ュ彛 */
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

/* from 鑳藉惁娌?super / 鐖舵帴鍙ｈ蛋鍒?target锛堢幆妫€娴嬬敤锛?*/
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
    /* 绗竴閬嶏細瑙ｆ瀽鐖剁被涓庣埗鎺ュ彛 */
    for (int i = 0; i < program->class_count; i++) {
        AstClass *cl = &program->classes[i];
        S->classes[i].super = -1;
        if (cl->super_name) {
            int si = class_index(S, cl->super_name);
            if (si < 0) {
                /* 鍏佽缁ф壙 classpath 涓婄殑绫伙紙渚嬪鍚庣画鐨?java/lang/Exception锛?*/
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
                /* 鍏佽瀹炵幇 classpath 涓婄殑澶栭儴鎺ュ彛銆傚綋鍓?ClassInfo 灞傛琛ㄥ彧淇濆瓨鏈紪璇?                   鍗曞厓鍐呯殑绫诲瀷涓嬫爣锛涘閮ㄦ帴鍙ｇ殑鏂规硶瑙ｆ瀽鍦ㄨ皟鐢ㄧ偣鎸?.class 瀹屾垚銆?*/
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
    /* 鐜娴嬶細绫荤户鎵块摼銆佹帴鍙ｆ墿灞曞浘銆佷互鍙婅法涓よ€呯殑鐜紙C implements C锛?*/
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

/* ---------- 鎶借薄鏂规硶涓庢帴鍙ｅ疄鐜?---------- */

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
        case AST_TY_BOOL_ARRAY: return "boolean[]";
        case AST_TY_BOOL_ARRAY2: return "boolean[][]";
        case AST_TY_BOOL_ARRAY3: return "boolean[][][]";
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
        case AST_TY_REF_ARRAY: return t.cls ? t.cls : "Object[]"; /* 鏄剧ず鐢ㄧ粍浠跺悕+[] 瑙佷笅 */
        case AST_TY_REF_ARRAY2: return t.cls ? t.cls : "Object[][]";
        case AST_TY_REF_ARRAY3: return t.cls ? t.cls : "Object[][][]";
        case AST_TY_OBJECT: return t.cls ? t.cls : "Object";
        case AST_TY_VOID: default: return "void";
    }
}

/* 褰㈠ m(int, String) 鐨勭鍚嶆枃鏈紝鐢ㄤ簬璇婃柇 */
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

/* 瑕嗗啓杩斿洖绫诲瀷锛氱浉鍚岋紝鎴栧紩鐢ㄧ被鍨嬪崗鍙橈紙瀛愯繑鍥炲彲璧嬬粰鐖惰繑鍥烇級锛泇oid 浠呭 void銆?*/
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

/* 娌?from 鐨勬帴鍙ｅ浘鏌ュ悓绛惧悕绁栧厛鏂规硶鐨勮繑鍥炵被鍨嬨€?*/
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

/* 瀵圭被/鎺ュ彛鑷韩姣忎釜瀹炰緥鏂规硶锛屾部瓒呯被涓庣埗鎺ュ彛妫€鏌ヨ鍐欒繑鍥炵被鍨嬪吋瀹规€с€?*/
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

/* 鍦ㄧ被缁ф壙閾句笂鎵?req 鐨勫叿浣撳疄鐜帮紱鎶借薄澹版槑鎴?static 閮戒笉绠楀疄鐜?   锛圝LS 8.4.8.1锛氭娊璞＄殑瑕嗗啓浼氥€屾尅浣忋€嶇埗绫荤殑瀹炵幇锛夈€?*/
static int generic_impl_compatible(const AstMethod *m, const AstMethod *req) {
    if (!m || !req || !m->name || !req->name) return 0;
    if (strcmp(m->name, req->name) != 0) return 0;
    if (m->param_count != req->param_count) return 0;
    for (int k = 0; k < req->param_count; k++) {
        const AstTypeRef *rp = &req->params[k].type;
        const AstTypeRef *mp = &m->params[k].type;
        if (rp->sig && rp->sig[0] == 'T' && rp->sig[1] &&
            rp->sig[2] == ';') {
            if (!is_ref_type(*mp)) return 0;
            continue;
        }
        char ba[128], bb[128];
        const char *da = ty_desc(*mp, ba, sizeof(ba));
        const char *db = ty_desc(*rp, bb, sizeof(bb));
        if (!da || !db || strcmp(da, db) != 0) return 0;
    }
    return 1;
}

/* 任何类都从 java/lang/Object 继承 public 的 equals/hashCode/toString，
   它们可以充当接口里同名同签名抽象方法的具体实现（JLS 9.4.3.4 / 8.1.1.1）。 */
static int object_public_method_matches(const AstMethod *m) {
    if (!m || !m->name) return 0;
    char rb[64], pb[128];
    const char *rd = ty_desc(m->return_type, rb, sizeof(rb));
    if (strcmp(m->name, "toString") == 0 && m->param_count == 0)
        return rd && strcmp(rd, "Ljava/lang/String;") == 0;
    if (strcmp(m->name, "hashCode") == 0 && m->param_count == 0)
        return rd && strcmp(rd, "I") == 0;
    if (strcmp(m->name, "equals") == 0 && m->param_count == 1) {
        const char *pd = ty_desc(m->params[0].type, pb, sizeof(pb));
        return rd && strcmp(rd, "Z") == 0 && pd &&
               strcmp(pd, "Ljava/lang/Object;") == 0;
    }
    return 0;
}

static int has_concrete_impl(const Sema *S, int ci, const AstMethod *req) {
    if (object_public_method_matches(req)) return 1;
    int guard = 0;
    for (int c = ci; c >= 0 && guard++ <= S->class_count; c = S->classes[c].super) {
        const AstClass *cl = S->classes[c].decl;
        for (int i = 0; i < cl->method_count; i++) {
            const AstMethod *m = &cl->methods[i];
            if (!method_same_signature(m, req) &&
                !generic_impl_compatible(m, req)) continue;
            if (m->is_static || m->is_abstract) return 0;
            return 1;
        }
    }
    return 0;
}

static int check_one_abstract(Sema *S, int ci, const AstClass *decl,
                              const AstMethod *req) {
    if (has_concrete_impl(S, ci, req)) return 0;
    if (getenv("CSGC_DEBUG_IMPL")) {
        fprintf(stderr, "DEBUG_IMPL class=%s req=%s pc=%d\n",
                S->classes[ci].decl->name, req->name, req->param_count);
        for (int k = 0; k < req->param_count; k++) {
            const AstTypeRef *t = &req->params[k].type;
            fprintf(stderr, "  REQ[%d] kind=%d cls=%s sig=%s\n", k, t->kind,
                    t->cls ? t->cls : "(null)", t->sig ? t->sig : "(null)");
        }
        for (int c = ci, g = 0; c >= 0 && g < 8; c = S->classes[c].super, g++) {
            const AstClass *cl = S->classes[c].decl;
            for (int i = 0; i < cl->method_count; i++) {
                const AstMethod *m = &cl->methods[i];
                if (!m->name || strcmp(m->name, req->name) != 0) continue;
                fprintf(stderr, "  CAND cls=%s pc=%d static=%d abs=%d\n",
                        cl->name, m->param_count, m->is_static, m->is_abstract);
                for (int k = 0; k < m->param_count; k++) {
                    const AstTypeRef *t = &m->params[k].type;
                    fprintf(stderr, "    M[%d] kind=%d cls=%s sig=%s\n", k,
                            t->kind, t->cls ? t->cls : "(null)",
                            t->sig ? t->sig : "(null)");
                }
            }
        }
    }
    char sig[160];
    method_sig_text(req, sig, sizeof(sig));
    char msg[352];
    snprintf(msg, sizeof(msg),
             "%s is not abstract and does not override abstract method %s in %s",
             S->classes[ci].decl->name, sig, decl->name);
    fail_at(S, req->line, req->col, msg);
    return -1;
}

/* 閫掑綊妫€鏌ヤ竴涓被鍨嬬殑鎵€鏈夛紙浼犻€掞級鐖舵帴鍙ｉ噷鐨勬娊璞℃柟娉?*/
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

/* JLS 8.1.1.1锛氬叿浣撶被蹇呴』瀹炵幇鎵€鏈夋娊璞℃柟娉曪紙鍚嚜宸卞０鏄庣殑锛夈€?   鎺ュ彛涓?abstract 绫绘妸杩欎欢浜嬬暀缁欏瓙绫伙紝杩欓噷鐩存帴鏀捐繃銆?*/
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

/* ---------- 榛樿鏂规硶鍐茬獊锛圝LS 9.4.1.3锛?---------- */

/* 涓€涓鍚嶅湪鏌愪釜鎺ュ彛閲岀殑澹版槑 */
typedef struct {
    int iface;              /* 澹版槑瀹冪殑鎺ュ彛鍦ㄧ被鍨嬭〃閲岀殑涓嬫爣 */
    const AstMethod *m;
} DefaultDecl;

/* ifaces[0..n) 閲屾湁娌℃湁銆屼笌 m 鍚岀鍚嶃€嶇殑鏂规硶锛涙湁灏卞啓鍏?out[(*count)++] */
static void collect_sig_decls(const Sema *S, const int *ifaces, int ifn,
                              const AstMethod *m, DefaultDecl *out, int *count,
                              int cap) {
    for (int i = 0; i < ifn && *count < cap; i++) {
        const AstClass *iface = S->classes[ifaces[i]].decl;
        for (int k = 0; k < iface->method_count; k++) {
            const AstMethod *cand = &iface->methods[k];
            if (!method_same_signature(cand, m)) continue;
            if (cand->is_static) continue;      /* static 涓嶅弬涓庣户鎵?*/
            out[*count].iface = ifaces[i];
            out[*count].m = cand;
            (*count)++;
            break;
        }
    }
}

/* JLS 9.4.1.3锛氫竴涓被鍨嬩粠涓や釜**鏃犲叧**鐨勭埗鎺ュ彛缁ф壙浜嗗悓绛惧悕鐨勯粯璁ゆ柟娉曟椂锛?   蹇呴』鍦ㄨ嚜韬噷瑕嗗啓涓€涓紱鍚﹀垯 javac 鎶?types A and B are incompatible銆?   鐩稿叧鐨勬帴鍙ｏ紙瀛愭帴鍙ｈ鍐欎簡鐖舵帴鍙ｇ殑锛変笉绠楀啿绐佲€斺€斿瓙鎺ュ彛鐨勫０鏄庤儨鍑恒€?*/
static int check_default_conflicts(Sema *S, int ci) {
    const AstClass *cl = S->classes[ci].decl;

    /* 鏀堕泦 ci 鐨勬墍鏈夛紙浼犻€掞級鐖舵帴鍙?*/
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
    /* 鍚屼竴涓鍚嶅彧鍒ゅ畾涓€娆★細浠庛€岄粯璁ゆ柟娉曘€嶅叆鎵嬮亶鍘?*/
    for (int i = 0; i < ifn && rc == 0; i++) {
        const AstClass *iface = S->classes[ifaces[i]].decl;
        for (int k = 0; k < iface->method_count && rc == 0; k++) {
            const AstMethod *m = &iface->methods[k];
            if (!m->name || m->is_ctor || m->is_static || m->is_abstract) continue;
            /* 宸茬粡澶勭悊杩囪繖涓鍚嶏紵鐪?i 涔嬪墠鐨勬帴鍙ｉ噷鏈夋病鏈夊悓鏍风殑榛樿鏂规硶 */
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

            /* 鏈被鍨嬶紙鎴栧畠鐨勭埗绫婚摼锛夎嚜宸卞０鏄庝簡灏辫鐩栦簡鎺ュ彛鐨勯粯璁ゆ柟娉?*/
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

            /* 鍙暀鏋佸ぇ鍏冿細琚洿鍏蜂綋鐨勫瓙鎺ュ彛瑕嗗啓鎺夌殑澹版槑涓嶇畻 */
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

/* 鎺ュ彛涓庢娊璞＄被涓嶈兘瀹炰緥鍖栵紙JLS 15.9.1锛?*/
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
        if (cl->is_record) continue;
        /* Java 中字段与方法分属不同命名空间（JLS 6.5.7），允许同名；
           SpringApplication 的字段 logStartupInfo 与 logStartupInfo(boolean)
           就是实际用例。 */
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

/* ---------- 鏋勯€犲櫒閾?---------- */

static int has_ctor(const AstClass *cl) {
    for (int i = 0; i < cl->method_count; i++) {
        if (cl->methods[i].is_ctor) return 1;
    }
    return 0;
}

/* JLS 8.8.9锛氱被娌℃湁澹版槑浠讳綍鏋勯€犲櫒鏃讹紝闅愬紡琛ヤ竴涓棤鍙傛瀯閫犲櫒锛?   璁块棶绾у埆涓庣被鐩稿悓锛屼綋鍐呭彧鏈夐殣寮?super()銆?*/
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

/* ---------- 灞€閮ㄧ被瀵?effectively-final 灞€閮ㄥ彉閲忕殑鎹曡幏 ---------- */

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
    /* 杩藉姞鑰屼笉鏄幓閲嶏細鍐呭眰鍚屽悕澹版槑閬斀澶栧眰锛屾仮澶嶄綔鐢ㄥ煙鏃舵寜 count 鍥為€€銆?*/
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

/* 鎸夎瘝娉曢『搴忔敹闆嗗眬閮ㄧ被澹版槑鐐逛箣鍓嶃€佷粛鍦ㄤ綔鐢ㄥ煙鍐呯殑灞€閮ㄥ彉閲忎笌褰㈠弬銆?   杩斿洖 1 琛ㄧず鎵惧埌浜嗙洰鏍囧眬閮ㄧ被澹版槑锛堟鏃朵繚鐣欐部閫斿€欓€夛級銆?*/
static int collect_scope_block(const AstBlock *b, const char *simple_name,
                               int target_line, CaptureCand **c, int *n);
static int collect_scope_stmt(const AstStmt *s, const char *simple_name,
                              int target_line, CaptureCand **c, int *n);

/* 瀛愬潡鏈夌嫭绔嬩綔鐢ㄥ煙锛氭湭鍛戒腑鐩爣鏃跺洖閫€鍏跺眬閮ㄥ０鏄庛€?*/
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
    for (int i = 0; i < cl->static_block_count; i++)
        for (int k = 0; k < cl->static_blocks[i].block.count; k++)
            collect_inner_decls_stmt(&cl->static_blocks[i].block.items[k], names, n);
    for (int i = 0; i < cl->instance_block_count; i++)
        for (int k = 0; k < cl->instance_blocks[i].block.count; k++)
            collect_inner_decls_stmt(&cl->instance_blocks[i].block.items[k], names, n);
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

/* ---------- 鍖垮悕绫伙細瀹氫綅鍒涘缓琛ㄨ揪寮忔墍鍦ㄦ柟娉曘€佹敹闆嗗彲瑙佸眬閮ㄥ彉閲?---------- */

static char *build_ast_descriptor(Sema *S, const AstMethod *m);

static int expr_has_anon_name(const AstExpr *e, const char *anon_name) {
    if (!e || !anon_name) return 0;
    switch (e->kind) {
        case AST_EX_NEW_OBJECT:
            if (e->u.new_object.is_anonymous && e->u.new_object.anon_name &&
                strcmp(e->u.new_object.anon_name, anon_name) == 0)
                return 1;
            for (int i = 0; i < e->u.new_object.arg_count; i++)
                if (expr_has_anon_name(e->u.new_object.args[i], anon_name))
                    return 1;
            return expr_has_anon_name(e->u.new_object.qualifier, anon_name);
        case AST_EX_BIN:
            return expr_has_anon_name(e->u.bin.lhs, anon_name) ||
                   expr_has_anon_name(e->u.bin.rhs, anon_name);
        case AST_EX_CMP:
            return expr_has_anon_name(e->u.cmp.lhs, anon_name) ||
                   expr_has_anon_name(e->u.cmp.rhs, anon_name);
        case AST_EX_LOGIC:
            return expr_has_anon_name(e->u.logic.lhs, anon_name) ||
                   expr_has_anon_name(e->u.logic.rhs, anon_name);
        case AST_EX_COND:
            return expr_has_anon_name(e->u.cond.cond, anon_name) ||
                   expr_has_anon_name(e->u.cond.then_expr, anon_name) ||
                   expr_has_anon_name(e->u.cond.else_expr, anon_name);
        case AST_EX_INCDEC:
        case AST_EX_NEG:
        case AST_EX_BITNOT:
        case AST_EX_NOT:
        case AST_EX_ARRAY_LENGTH:
            return expr_has_anon_name(e->u.operand, anon_name);
        case AST_EX_CALL:
            if (expr_has_anon_name(e->u.call.receiver, anon_name)) return 1;
            for (int i = 0; i < e->u.call.arg_count; i++)
                if (expr_has_anon_name(e->u.call.args[i], anon_name)) return 1;
            return 0;
        case AST_EX_FIELD:
            return expr_has_anon_name(e->u.field.object, anon_name);
        case AST_EX_NEW_ARRAY:
            return expr_has_anon_name(e->u.new_array.size, anon_name) ||
                   expr_has_anon_name(e->u.new_array.size2, anon_name) ||
                   expr_has_anon_name(e->u.new_array.size3, anon_name) ||
                   expr_has_anon_name(e->u.new_array.init, anon_name);
        case AST_EX_ARRAY_LOAD:
            return expr_has_anon_name(e->u.at.array, anon_name) ||
                   expr_has_anon_name(e->u.at.index, anon_name);
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST:
            return expr_has_anon_name(e->u.typeop.operand, anon_name);
        case AST_EX_ASSIGN:
            return expr_has_anon_name(e->u.assign.lhs, anon_name) ||
                   expr_has_anon_name(e->u.assign.rhs, anon_name);
        case AST_EX_ARRAY_INIT:
            for (int i = 0; i < e->u.array_init.count; i++)
                if (expr_has_anon_name(e->u.array_init.items[i], anon_name))
                    return 1;
            return 0;
        default:
            return 0;
    }
}

static int block_has_anon_name(const AstBlock *b, const char *anon_name);

static int stmt_has_anon_name(const AstStmt *s, const char *anon_name) {
    if (!s) return 0;
    if (expr_has_anon_name(s->expr, anon_name) ||
        expr_has_anon_name(s->index, anon_name) ||
        expr_has_anon_name(s->index2, anon_name) ||
        expr_has_anon_name(s->index3, anon_name) ||
        expr_has_anon_name(s->object, anon_name) ||
        expr_has_anon_name(s->for_cond, anon_name))
        return 1;
    for (int i = 0; i < s->arg_count; i++)
        if (expr_has_anon_name(s->args[i], anon_name)) return 1;
    if (block_has_anon_name(&s->then_block, anon_name) ||
        block_has_anon_name(&s->else_block, anon_name) ||
        block_has_anon_name(&s->for_body, anon_name) ||
        block_has_anon_name(&s->try_block, anon_name) ||
        block_has_anon_name(&s->finally_block, anon_name))
        return 1;
    if (s->for_init && stmt_has_anon_name(s->for_init, anon_name)) return 1;
    if (s->for_update && stmt_has_anon_name(s->for_update, anon_name)) return 1;
    if (s->labeled_stmt && stmt_has_anon_name(s->labeled_stmt, anon_name)) return 1;
    for (int i = 0; i < s->case_count; i++)
        if (block_has_anon_name(&s->cases[i].body, anon_name)) return 1;
    for (int i = 0; i < s->catch_count; i++)
        if (block_has_anon_name(&s->catches[i].body, anon_name)) return 1;
    return 0;
}

static int block_has_anon_name(const AstBlock *b, const char *anon_name) {
    if (!b) return 0;
    for (int i = 0; i < b->count; i++)
        if (stmt_has_anon_name(&b->items[i], anon_name)) return 1;
    return 0;
}

static void collect_anon_locals_block(Sema *S, const AstBlock *b, int max_line,
                                      CaptureCand **c, int *cn);

/* 匿名类可以捕获外层 instanceof 模式变量，例如
   if (!(x instanceof T d)) return; new Base() { use(d); }。 */
static void collect_anon_pattern_expr(Sema *S, const AstExpr *e, int max_line,
                                      CaptureCand **c, int *cn, int depth) {
    if (!e || depth > 64) return;
    if (e->kind == AST_EX_INSTANCEOF && e->u.typeop.pattern_name &&
        e->line <= max_line) {
        AstTypeRef ty = ast_ty_from_binary(S, e->u.typeop.type_name);
        cap_add_cand(c, cn, e->u.typeop.pattern_name, ty);
    }
    switch (e->kind) {
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST:
            collect_anon_pattern_expr(S, e->u.typeop.operand, max_line, c, cn,
                                      depth + 1);
            break;
        case AST_EX_BIN:
            collect_anon_pattern_expr(S, e->u.bin.lhs, max_line, c, cn, depth + 1);
            collect_anon_pattern_expr(S, e->u.bin.rhs, max_line, c, cn, depth + 1);
            break;
        case AST_EX_CMP:
            collect_anon_pattern_expr(S, e->u.cmp.lhs, max_line, c, cn, depth + 1);
            collect_anon_pattern_expr(S, e->u.cmp.rhs, max_line, c, cn, depth + 1);
            break;
        case AST_EX_LOGIC:
            collect_anon_pattern_expr(S, e->u.logic.lhs, max_line, c, cn, depth + 1);
            collect_anon_pattern_expr(S, e->u.logic.rhs, max_line, c, cn, depth + 1);
            break;
        case AST_EX_NOT:
        case AST_EX_NEG:
            collect_anon_pattern_expr(S, e->u.operand, max_line, c, cn, depth + 1);
            break;
        case AST_EX_COND:
            collect_anon_pattern_expr(S, e->u.cond.cond, max_line, c, cn, depth + 1);
            collect_anon_pattern_expr(S, e->u.cond.then_expr, max_line, c, cn,
                                      depth + 1);
            collect_anon_pattern_expr(S, e->u.cond.else_expr, max_line, c, cn,
                                      depth + 1);
            break;
        case AST_EX_CALL:
            collect_anon_pattern_expr(S, e->u.call.receiver, max_line, c, cn,
                                      depth + 1);
            for (int i = 0; i < e->u.call.arg_count; i++)
                collect_anon_pattern_expr(S, e->u.call.args[i], max_line, c, cn,
                                          depth + 1);
            break;
        default:
            break;
    }
}

static void collect_anon_locals_stmt(Sema *S, const AstStmt *s, int max_line,
                                     CaptureCand **c, int *cn) {
    if (!s) return;
    if (s->kind == AST_ST_DECL && s->name && s->line <= max_line)
        cap_add_cand(c, cn, s->name, s->type);
    collect_anon_pattern_expr(S, s->expr, max_line, c, cn, 0);
    collect_anon_pattern_expr(S, s->for_cond, max_line, c, cn, 0);
    if (s->for_init) collect_anon_locals_stmt(S, s->for_init, max_line, c, cn);
    if (s->labeled_stmt) collect_anon_locals_stmt(S, s->labeled_stmt, max_line, c, cn);
    collect_anon_locals_block(S, &s->then_block, max_line, c, cn);
    collect_anon_locals_block(S, &s->else_block, max_line, c, cn);
    collect_anon_locals_block(S, &s->for_body, max_line, c, cn);
    collect_anon_locals_block(S, &s->try_block, max_line, c, cn);
    collect_anon_locals_block(S, &s->finally_block, max_line, c, cn);
    for (int i = 0; i < s->case_count; i++)
        collect_anon_locals_block(S, &s->cases[i].body, max_line, c, cn);
    for (int i = 0; i < s->catch_count; i++)
        collect_anon_locals_block(S, &s->catches[i].body, max_line, c, cn);
}

static void collect_anon_locals_block(Sema *S, const AstBlock *b, int max_line,
                                      CaptureCand **c, int *cn) {
    if (!b) return;
    for (int i = 0; i < b->count; i++)
        collect_anon_locals_stmt(S, &b->items[i], max_line, c, cn);
}

/* 涓哄眬閮ㄧ被鏀堕泦澶栧眰鏂规硶/鍙傛暟鍊欓€夈€佽瘑鍒叾鑷敱鍙橀噺骞跺悎鎴愭崟鑾峰瓧娈碉紝
   鍚屾椂缁欐瘡涓瀯閫犲櫒鍓嶇疆鎹曡幏鍙傛暟骞跺湪 super/this 璋冪敤鍚庡啓鍥炲瓧娈点€?*/
static int setup_capture_class(Sema *S, AstClass *cl) {
    if (!cl || (!cl->is_local && !cl->is_anonymous) || !cl->outer_name) return 0;
    const AstClass *outer = NULL;
    for (int i = 0; i < S->class_count; i++) {
        if (S->classes[i].decl && S->classes[i].decl->name &&
            strcmp(S->classes[i].decl->name, cl->outer_name) == 0) {
            outer = S->classes[i].decl;
            break;
        }
    }
    if (!outer) return 0;

    /* 鍙敹闆嗗眬閮ㄧ被澹版槑鎵€鍦ㄧ殑閭ｄ釜澶栧眰鏂规硶鐨勫舰鍙傚強澹版槑鐐瑰墠浠嶅湪浣滅敤鍩熺殑灞€閮ㄥ彉閲忋€?*/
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
    if (cl->is_anonymous) {
        const char *marker = cl->name ? strrchr(cl->name, '$') : NULL;
        for (int mi = 0; marker && mi < outer->method_count; mi++) {
            AstMethod *m = &outer->methods[mi];
            if (!block_has_anon_name(&m->body, marker)) continue;
            found_scope = 1;
            if (!cl->enclosing_method) {
                cl->enclosing_method = dup_text(m->is_ctor ? "<init>" : m->name);
                cl->enclosing_desc = build_ast_descriptor(S, m);
            }
            for (int k = 0; k < m->param_count; k++)
                cap_add_cand(&cands, &cn, m->params[k].name, m->params[k].type);
            collect_anon_locals_block(S, &m->body, cl->line, &cands, &cn);
            break;
        }
    } else {
        for (int mi = 0; mi < outer->method_count && !found_scope; mi++) {
            AstMethod *m = &outer->methods[mi];
            int save = cn;
            for (int k = 0; k < m->param_count; k++)
                cap_add_cand(&cands, &cn, m->params[k].name, m->params[k].type);
            if (simple && collect_scope_block(&m->body, simple, cl->line,
                                              &cands, &cn)) {
                found_scope = 1;
                if (!cl->enclosing_method) {
                    cl->enclosing_method = dup_text(m->is_ctor ? "<init>" : m->name);
                    cl->enclosing_desc = build_ast_descriptor(S, m);
                }
                break;
            }
            cap_truncate(cands, &cn, save);
        }
    }
    if (!found_scope) {
        /* 閫€鍖栬矾寰勶細鏃犳硶瀹氫綅澹版槑鐐规椂閫€鍥炲彧鎵弿鏂规硶褰㈠弬锛岄伩鍏嶈璺ㄦ柟娉曟崟鑾枫€?*/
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
    for (int i = 0; i < cl->static_block_count; i++)
        scan_cap_block(&cl->static_blocks[i].block, cands, cn, &used, &un, 0);
    for (int i = 0; i < cl->instance_block_count; i++)
        scan_cap_block(&cl->instance_blocks[i].block, cands, cn, &used, &un, 0);
    for (int i = 0; i < cl->method_count; i++)
        scan_cap_block(&cl->methods[i].body, cands, cn, &used, &un, 0);

    for (int i = 0; i < un; i++) {
        const char *nm = used[i];
        if (cap_has_name(inner_decl, inner_n, nm)) continue;
        AstTypeRef ty = ast_ty_builtin(AST_TY_OBJECT);
        for (int k = cn - 1; k >= 0; k--) {
            if (strcmp(cands[k].name, nm) == 0) { ty = cands[k].type; break; }
        }
        /* 鍚堟垚鎹曡幏瀛楁 */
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

    /* 鏋勯€犲櫒鍓嶇疆鎹曡幏鍙傛暟锛屽苟鍐欏洖鎹曡幏瀛楁 */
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

/* 闈?static 鎴愬憳鍐呴儴绫伙細鍚堟垚 this$0 瀛楁锛屽苟缁欐瘡涓瀯閫犲櫒鍓嶇疆澶栧眰瀹炰緥鍙傛暟锛?   鍦ㄦ瀯閫犲櫒璋冪敤 super/this 涔嬪悗鍐欏叆 this$0銆傝皟鐢ㄧ偣鍙傛暟鐢?AST_EX_NEW_OBJECT
   瑙ｆ瀽鏃惰嚜鍔ㄥ墠缃€?*/
static int setup_inner_class(Sema *S, AstClass *cl) {
    if (!cl || !cl->outer_name || cl->is_local || cl->is_anonymous ||
        cl->is_static_nested || cl->is_interface)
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
        /* 鎻掑叆 this.this$0 = this$0; 浣嶄簬鏄惧紡/闅愬紡 super 璋冪敤涔嬪悗 */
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

/* 鍖垮悕绫诲湪瀹炰緥涓婁笅鏂囷紙闈?static 鏂规硶/瀹炰緥瀛楁鍒濆鍖栧紡锛夊垱寤烘椂锛屼笌澶栧眰瀹炰緥寤虹珛
   璇嶆硶鍏崇郴锛氬悎鎴?this$0 瀛楁涓庢瀯閫犲櫒棣栧弬锛岃皟鐢ㄧ偣鐢?new 瑙ｆ瀽鑷姩鍓嶇疆 this銆?*/
static int setup_anonymous_outer(Sema *S, AstClass *cl) {
    if (!cl || !cl->is_anonymous || !cl->outer_name || cl->has_outer_this) return 0;
    const char *marker = cl->name ? strrchr(cl->name, '$') : NULL;
    if (!marker) return 0;
    int oi = class_index(S, cl->outer_name);
    if (oi < 0) return 0;
    const AstClass *outer = S->classes[oi].decl;
    if (!outer) return 0;
    int instance_ctx = 0;
    for (int i = 0; i < outer->field_count && !instance_ctx; i++) {
        if (!outer->fields[i].is_static &&
            expr_has_anon_name(outer->fields[i].init, marker))
            instance_ctx = 1;
    }
    for (int i = 0; i < outer->method_count && !instance_ctx; i++) {
        const AstMethod *m = &outer->methods[i];
        if (m->is_static) continue;
        if (block_has_anon_name(&m->body, marker)) instance_ctx = 1;
    }
    if (!instance_ctx) return 0;
    cl->has_outer_this = 1;
    int has = 0;
    for (int i = 0; i < cl->field_count; i++)
        if (cl->fields[i].name && strcmp(cl->fields[i].name, "this$0") == 0) has = 1;
    if (!has) {
        AstField *nf = realloc(cl->fields, (size_t)(cl->field_count + 1) * sizeof(*nf));
        if (!nf) { fail_at(S, cl->line, cl->col, "out of memory"); return -1; }
        cl->fields = nf;
        AstField *f = &cl->fields[cl->field_count++];
        memset(f, 0, sizeof(*f));
        f->name = dup_text("this$0");
        f->type = ast_ty_object(cl->outer_name);
        f->access = AST_ACCESS_PRIVATE;
        f->line = cl->line;
        f->col = cl->col;
        if (!f->name) { fail_at(S, cl->line, cl->col, "out of memory"); return -1; }
    }
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (!m->is_ctor) continue;
        AstParam *np = realloc(m->params, (size_t)(m->param_count + 1) * sizeof(*np));
        if (!np) { fail_at(S, m->line, m->col, "out of memory"); return -1; }
        m->params = np;
        if (m->param_count > 0)
            memmove(&m->params[1], &m->params[0], (size_t)m->param_count * sizeof(*np));
        memset(&m->params[0], 0, sizeof(*np));
        m->params[0].name = dup_text("this$0");
        m->params[0].type = ast_ty_object(cl->outer_name);
        m->param_count++;
        if (!m->params[0].name) { fail_at(S, m->line, m->col, "out of memory"); return -1; }
        AstStmt st;
        memset(&st, 0, sizeof(st));
        st.kind = AST_ST_FIELD_STORE;
        st.line = m->line;
        st.col = m->col;
        st.name = dup_text("this$0");
        st.expr = ast_alloc_expr();
        st.object = ast_alloc_expr();
        if (!st.name || !st.expr || !st.object) { fail_at(S, m->line, m->col, "out of memory"); return -1; }
        st.object->kind = AST_EX_NAME;
        st.object->line = m->line;
        st.object->col = m->col;
        st.object->u.name.name = dup_text("this");
        st.expr->kind = AST_EX_NAME;
        st.expr->line = m->line;
        st.expr->col = m->col;
        st.expr->u.name.name = dup_text("this$0");
        int at = (m->body.count > 0 && m->body.items[0].kind == AST_ST_CTOR_CALL) ? 1 : 0;
        AstStmt *items = realloc(m->body.items, (size_t)(m->body.count + 1) * sizeof(*items));
        if (!items) { fail_at(S, m->line, m->col, "out of memory"); return -1; }
        m->body.items = items;
        if (m->body.count > at)
            memmove(&items[at + 1], &items[at], (size_t)(m->body.count - at) * sizeof(*items));
        items[at] = st;
        m->body.count++;
    }
    return 0;
}

/* 鎶婃瘡涓瀯閫犲櫒瑙勮寖鍖栵細棣栧彞蹇呴』鏄樉寮忔瀯閫犲櫒璋冪敤锛屽惁鍒欒ˉ涓€涓殣寮?super()
   锛圝LS 8.8.7锛夈€傝繖涓€姝ュ湪 resolve 涔嬪墠瀹屾垚锛屼箣鍚庢瀯閫犲櫒閾惧氨鏄櫘閫氳鍙ャ€?*/
static int normalize_ctors(Sema *S, AstClass *cl) {
    /* 鎺ュ彛娌℃湁鏋勯€犲櫒锛圝LS 9.1.5锛夛紝涓嶈琛?<init> */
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

/* JLS 7.6锛氫竴涓紪璇戝崟鍏冩渶澶氫竴涓?public 椤跺眰绫汇€俲avac 鐨勫畬鏁磋鍒欒繕瑕佹眰鏂囦欢鍚嶄笌
   涔嬬浉鍚岋紱鏈伐绋嬬殑鐢ㄤ緥鏂囦欢鍚嶆槸 snake_case锛屽洜姝ゅ彧妫€鏌ユ暟閲忋€?*/
static int check_unit_visibility(Sema *S, const AstProgram *p) {
    for (int i = 0; i < p->class_count; i++) {
        const AstClass *cl = &p->classes[i];
        if (!cl->is_public || cl->is_nested) continue;
        /* 妯″潡鎵圭紪璇戞妸澶氫釜婧愭枃浠跺悎骞跺埌鍚屼竴寮犵被鍨嬭〃锛屾寜澹版槑鐨勬簮鏂囦欢鍒嗙粍妫€鏌?*/
        for (int k = 0; k < i; k++) {
            const AstClass *seen = &p->classes[k];
            if (!seen->is_public || seen->is_nested) continue;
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

/* ---------- 鎻忚堪绗?---------- */

static char *build_ast_descriptor(Sema *S, const AstMethod *m) {
    char buf[1024];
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

/* 瑙ｆ瀽涓€涓瓧娈垫弿杩扮锛堝彲鑳芥槸杩斿洖绫诲瀷锛屼篃鍙兘鏄弬鏁拌〃涓殑涓€椤癸級锛?   鎶?*pp 鎺ㄨ繘鍒拌鎻忚堪绗︿箣鍚庛€傚紩鐢ㄧ被鍨嬪悕浼?intern 杩?S 鐨勪复鏃舵睜銆?*/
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

/* 瑙ｆ瀽瀛楁鎻忚堪绗︼紙濡?I銆丩java/lang/String;銆乕I锛夈€?*/
static AstTypeRef ty_from_field_desc(Sema *S, const char *desc) {
    const char *p = desc;
    return ty_from_desc_at(S, &p);
}

/* ---------- 澶栭儴绫伙紙classpath / Bootstrap锛夌殑鎴愬憳鏌ユ壘 ---------- */

static AstAccess ast_access_from_flags(uint16_t flags) {
    if (flags & ACC_PUBLIC) return AST_ACCESS_PUBLIC;
    if (flags & ACC_PROTECTED) return AST_ACCESS_PROTECTED;
    if (flags & ACC_PRIVATE) return AST_ACCESS_PRIVATE;
    return AST_ACCESS_PACKAGE;
}

/* 甯搁噺姹犱笅鏍囨寚鍚?CONSTANT_Class 鏃跺彇鍏朵簩杩涘埗鍚嶏紙鐢ㄤ簬 super_class / interfaces锛夈€?*/
static const char *cf_cp_class_name_at(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

/* 鎶婃柟娉曟弿杩扮 + 璁块棶鏍囧織杞崲鎴愭帴杩?AstMethod 鐨勪复鏃剁粨鏋勶紝渚涘弬鏁伴€傜敤鎬т笌
   瀹炲弬妫€鏌ュ鐢紙params 鏁扮粍鐢辫皟鐢ㄦ柟 free锛夈€?*/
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
    char *desc;              /* malloc锛氬懡涓柟娉曠殑鎻忚堪绗?*/
    char *signature;         /* malloc锛氭硾鍨?Signature锛屽彲鑳戒负 NULL */
    char *decl_owner;        /* malloc锛氱湡姝ｅ０鏄庤鏂规硶鐨勭被浜岃繘鍒跺悕 */
    uint16_t flags;          /* 鍘熷鏂规硶璁块棶鏍囧織 */
    int access;              /* AstAccess */
    int is_static;
    int is_varargs;
    int is_interface_owner;  /* 鍛戒腑鏂规硶鐨勫０鏄庣被鏄帴鍙?*/
    int receiver_is_interface; /* 璋冪敤鎺ユ敹鑰呯殑闈欐€佺被鍨嬫湰韬槸鎺ュ彛 */
    uint16_t owner_flags;    /* 澹版槑绫昏嚜韬殑 ACC_INTERFACE / ACC_ABSTRACT 绛?*/
    char **throws_names;     /* 澶栭儴鏂规硶鐨?Exceptions 灞炴€э紙浜岃繘鍒跺悕锛?*/
    int throws_count;
} ExternalMethodHit;

/* 娌垮閮ㄧ被鐨?super 閾句笌鐖舵帴鍙ｅ浘鍋氫竴娆℃寜鍚嶆煡鎵撅紙JVMS 5.4.3.3 / 5.4.3.4锛夛紝
   mode 涓庢湰鍦?method_lookup 鐩稿悓锛歀OOK_EXACT 鈫?LOOK_VARARGS 鈫?LOOK_ARITY 鈫?LOOK_ANY銆?   姣忓眰绫绘枃浠舵寜闇€璇诲彇锛屽懡涓悗澶嶅埗鎵€闇€瀛楃涓茬珛鍗抽噴鏀捐В鐮佺粨鏋溿€?*/
/* 外部方法泛型 Signature 的第 idx 个形参若为裸类型变量（TR;），返回其
   签名文本；用于重载选择时把擦除后的 Object 形参识别为可接收
   lambda/方法引用，具体类型留待选中后按接收者泛型视图代入。 */
static const char *generic_sig_skip_type(const char *p);
static const char *generic_sig_skip_formals(const char *p);
static int external_sig_param_type_var(const char *sig, int idx,
                                       char *buf, size_t cap) {
    if (!sig || idx < 0) return 0;
    const char *p = generic_sig_skip_formals(sig);
    if (!p || *p != '(') return 0;
    p++;
    for (int i = 0; i < idx && *p && *p != ')'; i++)
        p = generic_sig_skip_type(p);
    if (!p || *p != 'T') return 0;
    const char *q = p + 1;
    while (*q && (isalnum((unsigned char)*q) || *q == '_' || *q == '$')) q++;
    if (*q != ';') return 0;
    size_t n = (size_t)(q + 1 - p);
    if (n >= cap) return 0;
    memcpy(buf, p, n);
    buf[n] = 0;
    return 1;
}

static int external_lookup_walk(Sema *S, const char *cls_name, const char *method_name,
                                AstExpr **args, int argc, int mode,
                                ExternalMethodHit *out, int depth,
                                int inherit, int static_only) {
    if (depth > 32 || !cls_name || !cls_name[0]) return 0;
    /* Symtab 缓存：同一外部类至多读盘+解析一次；命中后复制的字符串
       立刻 dup（out->* 自有），借用 cf 不跨越本层递归。 */
    const ClassFile *cf = symtab_external_cf(cls_name, S->classpath);
    if (!cf) return 0;
    int found = 0;
    int best_score = -1;
    if (depth == 0) {
        out->receiver_is_interface = (cf->access_flags & ACC_INTERFACE) ? 1 : 0;
    }
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        const char *nm = cf_utf8(cf, mi->name_index);
        if (!nm || strcmp(nm, method_name) != 0) continue;
        if (mi->access_flags & ACC_BRIDGE) continue; /* 跳过泛型桥方法 */
        if (static_only && !(mi->access_flags & ACC_STATIC)) continue;
        const char *d = cf_utf8(cf, mi->desc_index);
        if (!d) continue;
        int match = 0;
        if (mode == LOOK_ANY) {
            match = 1;
        } else if (mode == LOOK_ARITY) {
            match = (desc_arg_count(d) == argc);
        } else {
            AstMethod tmp;
            if (external_desc_to_ast_method(S, d, mi->access_flags, &tmp) == 0) {
                const char *gsig = mi->signature_index
                                       ? cf_utf8(cf, mi->signature_index)
                                       : NULL;
                if (gsig) {
                    const char *gp = generic_sig_skip_formals(gsig);
                    if (gp && *gp == '(') gp++;
                    for (int pi = 0; pi < tmp.param_count; pi++) {
                        if (!gp || !*gp || *gp == ')') break;
                        const char *ge = generic_sig_skip_type(gp);
                        if (!ge || ge <= gp) break;
                        size_t gl = (size_t)(ge - gp);
                        if (gl < 1000) {
                            char gbuf[1000];
                            memcpy(gbuf, gp, gl);
                            gbuf[gl] = 0;
                            if (gbuf[0] == 'L' || gbuf[0] == '[')
                                tmp.params[pi].type.sig = sema_intern(S, gbuf);
                            char tbuf[80];
                            if (external_sig_param_type_var(gsig, pi, tbuf,
                                                            sizeof(tbuf)))
                                tmp.params[pi].type.sig = sema_intern(S, tbuf);
                        }
                        gp = ge;
                    }
                }
                if (mode == LOOK_EXACT) {
                    match = params_applicable(S, &tmp, args, argc);
                } else {
                    match = params_applicable_varargs_pack(S, &tmp, args, argc);
                }
                free(tmp.params);
            }
        }
        if (getenv("CSGC_DEBUG_ARGS") && method_name &&
            strcmp(method_name, "addRule") == 0)
            fprintf(stderr, "EXTMATCH mode=%d d=%s match=%d\n", mode, d, match);
        if (!match) continue;
        int spec_score = 0;
        if (mode == LOOK_EXACT && args) {
            AstMethod sm;
            if (external_desc_to_ast_method(S, d, mi->access_flags, &sm) == 0) {
                for (int ai = 0; ai < argc && ai < sm.param_count; ai++) {
                    if (!args[ai] || is_poly_expr(args[ai])) continue;
                    if (ty_same(sm.params[ai].type, args[ai]->ty))
                        spec_score += 2;
                    else if (ty_assignable(S, sm.params[ai].type, args[ai]->ty)) {
                        spec_score += 1;
                        /* 数组实参优先选择数组形参（如 Stream.of(String[])
                           应命中 of(T...) 而非 of(T) 的 Object 形参）。 */
                        if (ast_ty_element(args[ai]->ty).kind != AST_TY_VOID &&
                            ast_ty_element(sm.params[ai].type).kind != AST_TY_VOID)
                            spec_score += 1;
                    }
                }
                free(sm.params);
            }
        }
        /* 擦除后多个重载同样适用时，选择形参更具体的候选，而不是声明顺序的第一个。
           例如 RedisTemplate.delete(K) 与 delete(Collection<K>) 传入 List 时，
           擦除形参分别是 Object 与 Collection，应选 Collection。 */
        if (found && spec_score < best_score) continue;
        if (found && spec_score == best_score) {
            int better = 0;
            if (mode == LOOK_EXACT && args && out->desc) {
                AstMethod cand_m, best_m;
                int cand_ok = external_desc_to_ast_method(S, d, mi->access_flags,
                                                          &cand_m) == 0;
                int best_ok = cand_ok &&
                    external_desc_to_ast_method(S, out->desc, out->flags,
                                                &best_m) == 0;
                if (cand_ok && best_ok)
                    better = method_params_more_specific(S, &cand_m, &best_m,
                                                         args, argc);
                if (cand_ok) free(cand_m.params);
                if (best_ok) free(best_m.params);
            }
            if (!better) continue;
        }
        if (getenv("CSGC_DEBUG_ARGS") && method_name &&
            strcmp(method_name, "addRule") == 0)
            fprintf(stderr, "EXTSEL mode=%d d=%s match=%d score=%d found=%d best=%d\n",
                    mode, d, match, spec_score, found, best_score);
        if (found) {
            free(out->desc);
            free(out->signature);
            free(out->decl_owner);
            for (int ti = 0; ti < out->throws_count; ti++)
                free(out->throws_names[ti]);
            free(out->throws_names);
            out->desc = NULL;
            out->signature = NULL;
            out->decl_owner = NULL;
            out->throws_names = NULL;
            out->throws_count = 0;
        }
        best_score = spec_score;
        const char *sig = mi->signature_index
                              ? cf_utf8(cf, mi->signature_index)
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
                return -1;
            }
            for (uint16_t ti = 0; ti < mi->throws_count; ti++) {
                const char *en = cf_cp_class_name_at(cf, mi->throws_types[ti]);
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
            return -1;
        }
        out->flags = mi->access_flags;
        out->access = ast_access_from_flags(mi->access_flags);
        out->is_static = (mi->access_flags & ACC_STATIC) ? 1 : 0;
        out->is_varargs = (mi->access_flags & ACC_VARARGS) ? 1 : 0;
        out->is_interface_owner = (cf->access_flags & ACC_INTERFACE) ? 1 : 0;
        out->owner_flags = cf->access_flags;
        found = 1;
        continue;
    }
    if (found) return 1;
    char super_name[256];
    super_name[0] = 0;
    const char *sn = cf_cp_class_name_at(cf, cf->super_class);
    if (sn && strlen(sn) < sizeof(super_name)) strcpy(super_name, sn);
    int icount = cf->interfaces_count;
    char (*inames)[256] = NULL;
    if (icount > 0) {
        inames = calloc((size_t)icount, sizeof(*inames));
        if (!inames) return -1;
        for (int k = 0; k < icount; k++) {
            const char *in = cf_cp_class_name_at(cf, cf->interfaces[k]);
            if (in && strlen(in) < sizeof(inames[k])) strcpy(inames[k], in);
            else inames[k][0] = 0;
        }
    }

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

/* 鏋勯€犲櫒涓嶇户鎵匡細鍙煡褰撳墠绫昏嚜宸辩殑 <init>銆傞€夋嫨椤哄簭涓庢櫘閫氭柟娉曚竴鑷达紱
   鏉炬暎 varargs 鍛戒腑鍚庣敱 check_external_ctor_call 璁板綍鎵撳寘浣嶇疆銆?*/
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
    char *const_str; /* 外部 static final String 常量值（ConstantValue 属性） */
    int const_type;  /* 外部 ConstantValue：0=非数值常量, 3=整数型, 5=长整型 */
    int64_t const_num;
    uint16_t flags;
    int access;
    int is_static;
    int is_final;
} ExternalFieldHit;

static int external_field_walk(Sema *S, const char *cls_name, const char *field_name,
                               ExternalFieldHit *out, int depth) {
    if (depth > 32 || !cls_name || !cls_name[0] || !field_name) return 0;
    /* Symtab 缓存：同一外部类至多读盘+解析一次 */
    const ClassFile *cf = symtab_external_cf(cls_name, S->classpath);
    if (!cf) return 0;
    int found = 0;
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        const FieldInfo *fi = &cf->fields[i];
        const char *nm = cf_utf8(cf, fi->name_index);
        if (!nm || strcmp(nm, field_name) != 0) continue;
        const char *d = cf_utf8(cf, fi->desc_index);
        if (!d) continue;
        const char *sig = fi->signature_index
                              ? cf_utf8(cf, fi->signature_index)
                              : NULL;
        const char *cs = NULL;
        int ctype = 0;
        int64_t cnum = 0;
        if (fi->constantvalue_index &&
            fi->constantvalue_index < cf->cp_count) {
            const CpEntry *cv = &cf->cp[fi->constantvalue_index];
            if (cv->tag == 8) {
                uint16_t si = cv->u.class_ref.name_index;
                cs = cf_utf8(cf, si);
            } else if (cv->tag == 3) {
                uint32_t bits = ((uint32_t)cv->u.integer.hi << 16) |
                                (uint32_t)cv->u.integer.lo;
                ctype = 3;
                cnum = (int64_t)(int32_t)bits;
            } else if (cv->tag == 5) {
                uint64_t bits = ((uint64_t)cv->u.lval.hi << 32) |
                                (uint64_t)cv->u.lval.lo;
                ctype = 5;
                cnum = (int64_t)bits;
            }
        }
        out->desc = dup_text(d);
        out->signature = sig ? dup_text(sig) : NULL;
        out->decl_owner = dup_text(cls_name);
        out->const_str = cs ? dup_text(cs) : NULL;
        out->const_type = ctype;
        out->const_num = cnum;
        if (!out->desc || (fi->signature_index && sig && !out->signature) ||
            !out->decl_owner || (cs && !out->const_str)) {
            free(out->desc);
            free(out->signature);
            free(out->decl_owner);
            free(out->const_str);
            out->desc = NULL;
            out->signature = NULL;
            out->decl_owner = NULL;
            out->const_str = NULL;
            return -1;
        }
        out->flags = fi->access_flags;
        out->access = ast_access_from_flags(fi->access_flags);
        out->is_static = (fi->access_flags & ACC_STATIC) ? 1 : 0;
        out->is_final = (fi->access_flags & ACC_FINAL) ? 1 : 0;
        found = 1;
        break;
    }
    if (found) return 1;

    char super_name[256];
    super_name[0] = 0;
    const char *sn = cf_cp_class_name_at(cf, cf->super_class);
    if (sn && strlen(sn) < sizeof(super_name)) strcpy(super_name, sn);
    int icount = cf->interfaces_count;
    char (*inames)[256] = NULL;
    if (icount > 0) {
        inames = calloc((size_t)icount, sizeof(*inames));
        if (!inames) return -1;
        for (int k = 0; k < icount; k++) {
            const char *in = cf_cp_class_name_at(cf, cf->interfaces[k]);
            if (in && strlen(in) < sizeof(inames[k])) strcpy(inames[k], in);
            else inames[k][0] = 0;
        }
    }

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
    free(hit->const_str);
    hit->desc = NULL;
    hit->signature = NULL;
    hit->decl_owner = NULL;
    hit->const_str = NULL;
}

/* 外部 static final 基本类型常量（如 @Order(Ordered.HIGHEST_PRECEDENCE + 1)
   中的 Ordered.HIGHEST_PRECEDENCE）：读取 class 文件 ConstantValue。 */
static int external_static_const_value(Sema *S, const char *owner,
                                       const char *name, ConstValue *out) {
    ExternalFieldHit hit;
    if (!out || resolve_external_field(S, owner, name, &hit) != 0) return 0;
    int ok = 0;
    if (hit.is_static && hit.is_final && hit.desc && hit.desc[1] == 0) {
        if (hit.const_type == 3) {
            switch (hit.desc[0]) {
                case 'I': out->kind = CONST_INT; out->i = (int32_t)hit.const_num; ok = 1; break;
                case 'B': out->kind = CONST_INT; out->i = (int8_t)hit.const_num; ok = 1; break;
                case 'S': out->kind = CONST_INT; out->i = (int16_t)hit.const_num; ok = 1; break;
                case 'C': out->kind = CONST_INT; out->i = hit.const_num & 0xffff; ok = 1; break;
                case 'Z': out->kind = CONST_BOOL; out->i = hit.const_num != 0; ok = 1; break;
                default: break;
            }
        } else if (hit.const_type == 5 && hit.desc[0] == 'J') {
            out->kind = CONST_LONG; out->l = hit.const_num; ok = 1;
        }
    }
    external_field_hit_free(&hit);
    return ok;
}

/* ---------- 外部泛型 Signature 的最小实参替换 ---------- */

typedef struct {
    char name[64];
    AstTypeRef type;
    int resolved; /* 0=浠呭０鏄庢湭鎺ㄦ柇锛?=宸茬粦瀹氾紝2=澶氫釜瀹炲弬绫诲瀷鍐茬獊 */
    char wildcard; /* 0=鍏蜂綋瀹炲弬锛?+' extends锛?-' super锛?*' 鏃犵晫閫氶厤绗?*/
    const char *bound; /* 声明上界 Signature，指向原签名；NULL 表示 Object */
} ExtTypeVar;

/* 未绑定类型变量按声明上界代入时的递归深度，防止 T 的上界再引用自身。 */
static int generic_unbound_depth;

typedef struct {
    ExtTypeVar items[32];
    int count;
} ExtTypeMap;

typedef struct {
    char name[64];
    const char *erasure;
} SemTypeVar;

static int sema_parse_type_vars(Sema *S, const char *text, SemTypeVar *out,
                                int max);
static int sema_collect_class_vars(Sema *S, const AstClass *cl,
                                   SemTypeVar *out, int max);
static void infer_local_erasure_map(Sema *S, ExtTypeMap *out);
static int sig_from_source(Sema *S, const char **pp, const SemTypeVar *vars,
                           int n, char *out, size_t cap, size_t *used);
static int sema_parse_src_arg_types(Sema *S, const char *text,
                                    const SemTypeVar *vars, int vn,
                                    AstTypeRef *out, int max);
static int build_type_sig(Sema *S, const AstTypeRef *t,
                          const SemTypeVar *vars, int n,
                          char *out, size_t cap);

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
    snprintf(var->name, sizeof(var->name), "%.63s", name);
    var->type = type;
    var->resolved = resolved;
    if (var->type.cls) var->type.cls = sema_intern(S, var->type.cls);
}

/* 方法自有类型变量遮蔽同名类类型变量（JLS 6.4.1）：从 class_map 移除同名项。 */
static void ext_map_remove_name(ExtTypeMap *map, const char *name) {
    if (!map || !name) return;
    for (int i = 0; i < map->count; i++) {
        if (strcmp(map->items[i].name, name) == 0) {
            memmove(&map->items[i], &map->items[i + 1],
                    (size_t)(map->count - i - 1) * sizeof(map->items[0]));
            map->count--;
            i--;
        }
    }
}

/* 璺宠繃涓€涓?JVMS 4.7.9.1 瀛楁/鏂规硶绫诲瀷绛惧悕锛岃繑鍥炵被鍨嬬粨灏惧悗鐨勪綅缃€?*/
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

/* 璺宠繃绫?鏂规硶鐨勭被鍨嬪舰鍙傛 <T:...;U:...;>銆?*/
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

/* 鑻ョ被鍨嬬鍚嶇洿鎺ユ槸绫诲瀷鍙橀噺锛堝 TT;锛夛紝澶嶅埗鍙橀噺鍚嶅苟杩斿洖 1銆?   鏁扮粍銆佸弬鏁板寲绫诲瀷绛夊鍚堢鍚嶄笉鍦ㄧ洿鎺ュ彉閲忔浛鎹㈠垏鐗囧唴銆?*/
static int generic_sig_var_name(const char *p, char *name, size_t cap) {
    if (!p || !name || cap == 0 || *p != 'T') return 0;
    p++;
    size_t n = 0;
    while (*p && *p != ';' && n + 1 < cap) name[n++] = *p++;
    name[n] = 0;
    return n > 0 && *p == ';';
}

/* 鏀堕泦 <T:Ljava/lang/Object;U:...;> 涓殑绫诲瀷鍙橀噺鍚嶃€?*/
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

        const char *bound = NULL;
        if (*p == ':') {
            p++;
            /* 首个绑定是接口时 JVMS 写作 `T::LInterface;`（类上界为空）。 */
            if (*p && *p != ':' && *p != '>') {
                bound = p;
                p = generic_sig_skip_type(p);
            }
        }
        while (*p == ':') {
            p++;
            if (*p && *p != ':' && *p != '>') {
                if (!bound) bound = p;
                p = generic_sig_skip_type(p);
            }
        }
        /* 上界直接指向原 Signature，避免把 512 字节缓冲放进栈上的类型映射。 */
        if (bound) var->bound = bound;
    }
    return map->count;
}

/* 瑙ｆ瀽 Lraw<args>; 褰㈠紡鐨勭被绫诲瀷绛惧悕锛涘墺绂诲祵濂楀疄鍙傦紝鍙繚鐣欐摝闄?raw 鍚嶅拰
   鏈€澶栧眰瀹炲弬鍖洪棿銆?*/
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
            /* JVMS Signature 用 '.' 分隔外层参数化类与其内部类，而类表/内部名
               使用 '$'（如 Outer<T>.Inner 对应二进制名 Outer$Inner）。 */
            raw[n++] = (*p == '.') ? '$' : *p;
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

/* 璺宠繃涓€涓被鍨嬪疄鍙傦紱JVM Signature 鐨勫涓疄鍙備箣闂存病鏈夐€楀彿銆?*/
static const char *generic_arg_skip(const char *p) {
    if (!p) return p;
    if (*p == '*') return p + 1;
    if (*p == '+' || *p == '-') p++;
    return generic_sig_skip_type(p);
}

/* 鍙栧弬鏁板寲绫诲瀷鏈€澶栧眰鏈€鍚庝竴涓被鍨嬪疄鍙備腑鐨勮８鍙橀噺鍚嶃€?   鐢ㄤ簬璇嗗埆 AGenericFunction<T,R> 鐨?R 杩斿洖浣嶇疆锛涢€氶厤绗︿粎鍓ユ帀涓€灞傛柟宸爣璁般€?*/
static int generic_sig_last_type_var(const char *sig, char *var, size_t cap,
                                     int *arr_depth) {
    if (arr_depth) *arr_depth = 0;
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
    while (*last == '[') { last++; if (arr_depth) (*arr_depth)++; }   /* IntFunction<[TA;> 这类数组形参 */
    return generic_sig_var_name(last, var, cap);
}

/* 取参数签名最后一个泛型实参的区间（去掉外层 +/- 通配符），
   用于 Function<T, Stream<R>> 这类嵌套返回变量的推断。 */
static int generic_sig_last_arg_span(const char *sig, const char **out_s,
                                     const char **out_e) {
    char raw[256];
    const char *args = NULL, *args_end = NULL;
    if (!generic_sig_class_parts(sig, raw, sizeof(raw), &args, &args_end,
                                 NULL) ||
        !args || !args_end || args == args_end)
        return 0;
    const char *p = args, *last = NULL, *last_end = NULL;
    while (p && p < args_end) {
        last = p;
        last_end = generic_arg_skip(p);
        p = last_end;
    }
    if (!last || !last_end || p != args_end) return 0;
    if (*last == '+' || *last == '-') last++;
    if (last >= last_end) return 0;
    *out_s = last;
    *out_e = last_end;
    return 1;
}

/* 鍙栦竴涓被鍨嬬鍚嶇殑鎿﹂櫎 raw 鍚嶏紱鏈浛鎹㈢被鍨嬪彉閲忔寜鍏朵笂鐣?Object 澶勭悊銆?*/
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
    /* 类型变量签名（TX;）的上界信息不在签名文本里：按擦除上界 Object 判定
       TX <: Object；同名类型变量彼此视为同一类型（如 Comparator<? super E>
       接受 Comparator<Object> 时 TE <: Ljava/lang/Object;）。 */
    if (*sub == 'T') {
        char vsub[64], vsup[64];
        if (!generic_sig_var_name(sub, vsub, sizeof(vsub))) return 0;
        if (*super == 'T') {
            if (!generic_sig_var_name(super, vsup, sizeof(vsup))) return 0;
            return strcmp(vsub, vsup) == 0;
        }
        if (*super == 'L') {
            char raw[256];
            const char *a = NULL, *ae = NULL;
            if (!generic_sig_class_parts(super, raw, sizeof(raw), &a, &ae, NULL))
                return 0;
            /* 类型变量 A 的上界可能不是 Object（如 A extends Annotation）：
               在擦除上界与上界父类链上使用这里解析出的声明上界判定。 */
            Sema *MS = (Sema *)(void *)S;
            SemTypeVar vars[64];
            int vn = 0;
            if (MS && MS->method && MS->method->type_params)
                vn = sema_parse_type_vars(MS, MS->method->type_params, vars, 64);
            if (MS && MS->cls && vn < 64)
                vn += sema_collect_class_vars(MS, MS->cls, vars + vn, 64 - vn);
            const char *bound = "java/lang/Object";
            for (int i = 0; i < vn; i++) {
                if (strcmp(vars[i].name, vsub) == 0) {
                    bound = vars[i].erasure;
                    break;
                }
            }
            return strcmp(raw, bound) == 0 ||
                   class_name_is_sub(S, bound, raw);
        }
        return 0;
    }
    if (*super == 'T') return 0;

    /* JLS 4.10.3：数组是 Object、Cloneable、Serializable 的子类型。
       引用数组元素协变已由上方共同维度剥离处理；基本类型数组不是 Object[] 的子类型。 */
    if (*sub == '[') {
        if (*super != 'L') return 0;
        char super_raw[256];
        if (!generic_sig_class_parts(super, super_raw, sizeof(super_raw),
                                     NULL, NULL, NULL))
            return 0;
        return strcmp(super_raw, "java/lang/Object") == 0 ||
               strcmp(super_raw, "java/lang/Cloneable") == 0 ||
               strcmp(super_raw, "java/io/Serializable") == 0;
    }
    if (*super == '[') return 0;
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

/* JLS 4.5.1 绫诲瀷瀹炲弬鍖呭惈鍏崇郴鐨勬暀瀛﹀垏鐗囷細
   - 鍏蜂綋涓嶅彉浣嶇疆瑕佹眰瀹屽叏鐩稿悓鐨勭被鍨嬶紱
   - ? extends B 鎺ュ彈 B 瀛愮被鍨?涓婄晫鏇寸獎鐨?extends 閫氶厤绗︼紱
   - ? super B 鎺ュ彈 B 瓒呯被鍨?涓嬬晫鏇村鐨?super 閫氶厤绗︼紱
   - 涓嶅缓妯￠€氶厤绗︽崟鑾峰悗鐨勫畬鏁寸被鍨嬪彉閲忔帹鏂€?*/
static AstTypeRef ext_generic_formal_bound(Sema *S, const char *owner, int index);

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
        if (generic_type_exact(dst, dst_end, src, src_end)) return 1;
        /* 源实参是类型变量（如 Class<E> 传给推断为 Class<Enum> 的形参）：
           其声明上界下的擦除可能正是目标类，按未检查转换接受。 */
        if (*src == 'T' && generic_sig_skip_type(src) == src_end) return 1;
        /* 原始类型实参（raw，如 Class<Filter> 里的 Filter）可经未检查转换
           赋给同 raw 的参数化实参（Class<Filter<X>>）。 */
        if (*dst == 'L' && *src == 'L' && dst < dst_end && src < src_end) {
            const char *db = dst, *sb = src;
            while (db < dst_end && *db != '<' && *db != ';') db++;
            while (sb < src_end && *sb != '<' && *sb != ';') sb++;
            int dst_param = db < dst_end && *db == '<';
            int src_param = sb < src_end && *sb == '<';
            if (dst_param && !src_param && (db - dst) == (sb - src) &&
                strncmp(dst, src, (size_t)(db - dst)) == 0)
                return 1;
        }
        return 0;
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
            return 0; /* 浠呭綋 dst 涓婄晫涓?Object 涓斿仛鎹曡幏杞崲鏃跺彲杩涗竴姝ユ斁瀹?*/
        return generic_sig_ref_subtype(S, src_bound, dst_bound);
    }

    /* dst 涓?? super B */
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

    /* raw 鐖剁被鍒板弬鏁板寲瀛愮被鐨勫疄鍙傛槧灏勪粛鐢辩户鎵?DFS 璐熻矗锛涜繖閲屽彧鍒ゅ畾鍚屼竴娉涘瀷
       raw 绫诲瀷鐨勫灞傚疄鍙傦紝閬垮厤鎶?Box<String> 閿欏綋鎴?Box<Object>銆?*/
    if (!dp || !dend || !sp || !send || strcmp(dst_raw, src_raw) != 0)
        return -1;

    int param_idx = 0;
    while (dp < dend && sp < send) {
        const char *dseg = generic_arg_skip(dp);
        const char *sseg = generic_arg_skip(sp);
        if (!dseg || dseg <= dp || dseg > dend ||
            !sseg || sseg <= sp || sseg > send)
            return 0;
        int ok;
        /* 源实参为无界通配符 * 时，实际捕获上界是被参数化类对应类型形参的
           声明上界（如 ObservationHandler<?> 即 ObservationHandler<? extends
           Observation$Context>），而不是 Object。 */
        if (*sp == '*' && sp + 1 == sseg && *dp == '+' && dp + 1 < dseg) {
            AstTypeRef b = ext_generic_formal_bound((Sema *)(void *)S,
                                                    src_raw, param_idx);
            if (b.kind == AST_TY_OBJECT && b.cls) {
                char bsig[300], dbound[512];
                snprintf(bsig, sizeof(bsig), "L%s;", b.cls);
                size_t dlen = (size_t)(dseg - (dp + 1));
                if (dlen >= sizeof(dbound)) dlen = sizeof(dbound) - 1;
                memcpy(dbound, dp + 1, dlen);
                dbound[dlen] = '\0';
                ok = generic_sig_ref_subtype(S, bsig, dbound);
            } else {
                ok = generic_arg_contains(S, dp, dseg, sp, sseg);
            }
        } else {
            ok = generic_arg_contains(S, dp, dseg, sp, sseg);
        }
        if (!ok) return 0;

        dp = dseg;
        sp = sseg;
        if (dp < dend && *dp == ',') dp++;
        if (sp < send && *sp == ',') sp++;
        param_idx++;
    }
    return dp == dend && sp == send;
}

/* 妫€鏌ユ柟娉曞舰鍙傜鍚嶄腑鏄惁瀛樺湪鈥滄帴鏀惰€呴€氶厤绗︽崟鑾峰彉閲忊€濈殑涓嶅彉宓屽浣跨敤銆?   鐩存帴 T 鍙檺鍒?extends/鏃犵晫鎹曡幏锛? super T 浠嶅彲鎸変笅鐣屽啓鍏ワ級锛涜繘鍏?   Pair<T>銆丆onsumer<T> 绛変笉鍙樼被鍨嬪疄鍙傚悗锛? super 鎹曡幏涔熶笉鑳芥帴鍙椾竴涓?   宸叉寜 String 鏋勯€犵殑宓屽瀵硅薄銆傛柟娉曠鍚嶈嚜韬啓鍑虹殑 ? extends/? super 浣跨敤
   鐐归€氶厤绗︿氦缁?generic_arg_contains锛屼笉鍦ㄦ鍋氭崟鑾疯韩浠芥嫆缁濄€?*/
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
                /* 浣跨敤鐐归€氶厤绗︾殑杈圭晫鐢卞疄鍙傚寘鍚鏌ュ鐞嗭紝閬垮厤鎶?                   Consumer<? super T> 涓?Consumer<T> 娣蜂负涓€璋堛€?*/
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
                /* 澶氭€佺洰鏍囧彧灞曞紑鏈€澶栧眰鍑芥暟寮忔帴鍙ｏ紱璁板綍璇ユ帴鍙ｇ殑鐩存帴瀹炲弬浣嶇疆銆?*/
                if (arg_index) *arg_index = index;
                return child_cap;
            }
            index++;
            if (q < args_end && *q == ',') q++;
        }
    }

    return 0;
}

/* 鎶婃浛鎹㈠悗鐨?Signature 鐗囨鍐欏叆鍥哄畾缂撳啿鍖恒€傚彧淇濈暀绫诲瀷缁撴瀯锛屼笉寤虹珛瀹屾暣
   鍙傛暟鍖?AST锛涘祵濂楀疄鍙備腑鐨勭被绫诲瀷鍙橀噺浼氳閫掑綊鏇挎崲銆?*/
static int generic_sig_emit(const char *p,
                            const ExtTypeMap *class_map,
                            const ExtTypeMap *method_map,
                            char *buf, size_t cap, size_t *len,
                            const char **next, int in_args) {
    if (!p || !buf || cap == 0 || !len) return 0;

    if (*p == 'T') {
        char name[64];
        if (!generic_sig_var_name(p, name, sizeof(name))) return 0;
        const ExtTypeVar *var = method_map ? ext_map_find(method_map, name) : NULL;
        if (!var) var = class_map ? ext_map_find(class_map, name) : NULL;

        const char *replacement = "Ljava/lang/Object;";
        char class_buf[320];
        /* 未推断的方法/类类型变量按声明上界代入，例如
           `<T extends Authentication> T getPrincipal()` 的返回值应视为
           Authentication，否则链式调用会按 Object 查找方法。 */
        if (var && var->resolved != 1 && var->bound && var->bound[0] &&
            generic_unbound_depth < 8) {
            generic_unbound_depth++;
            size_t before = *len;
            const char *bn = NULL;
            int ok = generic_sig_emit(var->bound, class_map, method_map,
                                      buf, cap, len, &bn, 0);
            generic_unbound_depth--;
            if (ok) {
                if (next) *next = generic_sig_skip_type(p);
                return 1;
            }
            *len = before;
            buf[*len] = 0;
        }
        if (var && var->resolved == 1) {
            if (var->type.sig) {
                replacement = var->type.sig;
            } else if (var->type.kind == AST_TY_STRING) {
                replacement = "Ljava/lang/String;";
            } else if (var->type.kind == AST_TY_OBJECT && var->type.cls) {
                snprintf(class_buf, sizeof(class_buf), "L%s;", var->type.cls);
                replacement = class_buf;
            } else {
                char dbuf[320];
                const char *d = ty_desc(var->type, dbuf, sizeof(dbuf));
                if (d) {
                    snprintf(class_buf, sizeof(class_buf), "%s", d);
                    replacement = class_buf;
                }
            }
        }
        char wild_buf[1100];
        if (in_args && var && var->resolved == 1 && var->wildcard) {
            /* 使用点已写出通配符时，捕获变量自身的通配符不能再叠加一层，
               否则会生成 `? super ? extends String` 这类非法签名（JVMS 4.7.9.1
               只接受一层 +/-）：此时只保留捕获变量的类型边界参与包含关系检查。
               捕获身份仍由 generic_param_capture_info 单独记录。 */
            int outer_wild = *len > 0 &&
                             (buf[*len - 1] == '+' || buf[*len - 1] == '-');
            if (outer_wild) {
                if (replacement[0] == '+' || replacement[0] == '-')
                    replacement++;
                else if (replacement[0] == '*')
                    replacement = "Ljava/lang/Object;";
            } else if (var->wildcard == '*') {
                /* 无名通配符按捕获上界代入：上界为 Object 时仍写作 `*`，
                   有界通配符则保留 `? extends Bound`，避免丢失形参上界。 */
                if (strcmp(replacement, "Ljava/lang/Object;") != 0) {
                    snprintf(wild_buf, sizeof(wild_buf), "+%s", replacement);
                    replacement = wild_buf;
                } else {
                    replacement = "*";
                }
            } else if (var->wildcard == '+' || var->wildcard == '-') {
                snprintf(wild_buf, sizeof(wild_buf), "%c%s", var->wildcard,
                         replacement);
                replacement = wild_buf;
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
                                      buf, cap, len, &after, 1) || !after)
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
                               buf, cap, len, next, in_args);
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

/* 瑙ｆ瀽涓€涓?Signature 绫诲瀷銆傛柟娉曡嚜鏈夌被鍨嬪彉閲忎紭鍏堜簬绫荤被鍨嬪彉閲忥紱鏈帹鏂?鍐茬獊鐨?   鏂规硶鍙橀噺鎸夊叾鎿﹂櫎涓婄晫 Object 澶勭悊銆傚弬鏁板寲绫诲瀷鐨勮涔夌被鍨嬪彇 raw 绫伙紝鍚屾椂鍦?   AstTypeRef.sig 淇濈暀鏇挎崲鍚庣殑瀹屾暣 Signature锛屼緵涓嬩竴绾ц皟鐢ㄧ户缁紶閫掑疄鍙傘€?
   未推断的类型变量若声明了上界，按上界解析，而不是一律当成 Object。 */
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
        } else if (var && var->bound && var->bound[0] && generic_unbound_depth < 8) {
            generic_unbound_depth++;
            AstTypeRef bound_ty;
            int ok = generic_sig_parse_type(S, var->bound, class_map, method_map,
                                            &bound_ty, NULL);
            generic_unbound_depth--;
            *out = ok ? bound_ty
                      : ast_ty_object(sema_intern(S, "java/lang/Object"));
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
        const char *inner = p;
        int dims = 0;
        while (*inner == '[') { dims++; inner++; }
        if (dims > 3) return 0;
        AstTypeRef base;
        const char *after = NULL;
        if (!generic_sig_parse_type(S, inner, class_map, method_map,
                                    &base, &after))
            return 0;
        if (base.kind == AST_TY_STRING) {
            if (dims == 3) *out = ast_ty_builtin(AST_TY_STRING_ARRAY3);
            else if (dims == 2) *out = ast_ty_builtin(AST_TY_STRING_ARRAY2);
            else *out = ast_ty_builtin(AST_TY_STRING_ARRAY);
        } else if (base.kind == AST_TY_OBJECT) {
            *out = ast_ty_ref_array(base.cls, dims >= 3 ? 3 : (dims == 2 ? 1 : 0));
        } else if (dims == 1 && base.kind == AST_TY_INT) *out = ast_ty_builtin(AST_TY_INT_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_LONG) *out = ast_ty_builtin(AST_TY_LONG_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_FLOAT) *out = ast_ty_builtin(AST_TY_FLOAT_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_DOUBLE) *out = ast_ty_builtin(AST_TY_DOUBLE_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_BYTE) *out = ast_ty_builtin(AST_TY_BYTE_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_CHAR) *out = ast_ty_builtin(AST_TY_CHAR_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_SHORT) *out = ast_ty_builtin(AST_TY_SHORT_ARRAY);
        else if (dims == 1 && base.kind == AST_TY_BOOL) *out = ast_ty_builtin(AST_TY_BOOL_ARRAY);
        else return 0;
        cursor = after;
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
                         &sig_next, 0) &&
        sig_len > 0 && (!next || sig_next == cursor)) {
        out->sig = sema_intern(S, substituted);
    }
    if (next) *next = cursor;
    return 1;
}

static int ext_generic_formal_names(Sema *S, const char *owner,
                                    ExtTypeMap *formals) {
    /* Symtab 缓存：外部 owner 类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(owner, S->classpath);
    if (cf) {
        const char *sig = cf->signature_index ? cf_utf8(cf, cf->signature_index) : NULL;
        return sig ? generic_sig_collect_formals(sig, formals) : 0;
    }
    /* 本单元正在编译的本地类没有 .class 可读：用源码类型参数表作为形参名。 */
    int ci = class_index(S, owner);
    if (ci >= 0) {
        const AstClass *cl = S->classes[ci].decl;
        SemTypeVar vars[64];
        int n = cl ? sema_collect_class_vars(S, cl, vars, 64) : 0;
        for (int i = 0; i < n; i++)
            ext_map_put(S, formals, vars[i].name,
                        ast_ty_object(vars[i].erasure), 0);
        return n;
    }
    return 0;
}

/* 无名通配符 `*` 的捕获上界：取被参数化类第 index 个类型形参的声明上界，
   无显式上界则为 Object。 */
static AstTypeRef ext_generic_formal_bound(Sema *S, const char *owner, int index) {
    AstTypeRef obj = ast_ty_object(sema_intern(S, "java/lang/Object"));
    if (!owner || index < 0) return obj;
    const ClassFile *cf = symtab_external_cf(owner, S->classpath);
    if (!cf) return obj;
    const char *sig = cf->signature_index ? cf_utf8(cf, cf->signature_index) : NULL;
    AstTypeRef result = obj;
    const char *p = sig;
    if (p && *p == '<') {
        p++;
        int i = 0;
        while (*p && *p != '>') {
            const char *nstart = p;
            while (*p && *p != ':' && *p != '>') p++;
            const char *bound = NULL;
            if (*p == ':') {
                p++;
                /* 首个绑定是接口时 JVMS 写作 `T::LInterface;`（类上界为空）。 */
                if (*p == ':') p++;
                if (*p && *p != ':' && *p != '>') {
                    bound = p;
                    p = generic_sig_skip_type(p);
                }
            }
            while (*p == ':') {
                p++;
                if (*p && *p != ':' && *p != '>') {
                    if (!bound) bound = p;
                    p = generic_sig_skip_type(p);
                }
            }
            (void)nstart;
            if (i == index && bound) {
                const char *np = NULL;
                AstTypeRef b;
                if (generic_sig_parse_type(S, bound, NULL, NULL, &b, &np))
                    result = b;
                break;
            }
            i++;
        }
    }
    return result;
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
            actual = ext_generic_formal_bound(S, parent_owner, i);
            /* 捕获上界保留通配符形状：B<S> 的捕获写成 B<?>，这样链式调用
               返回类类型变量时不会坍缩成裸类型/Object 而丢方法。 */
            if (actual.kind == AST_TY_OBJECT && actual.cls) {
                ExtTypeMap bf;
                memset(&bf, 0, sizeof(bf));
                int bn = ext_generic_formal_names(S, actual.cls, &bf);
                if (bn > 0) {
                    char sbuf[512];
                    int sn = snprintf(sbuf, sizeof(sbuf), "L%s<", actual.cls);
                    for (int k = 0; k < bn && sn > 0 &&
                                    (size_t)sn + 2 < sizeof(sbuf); k++)
                        sn += snprintf(sbuf + sn, sizeof(sbuf) - (size_t)sn, "*");
                    if (sn > 0 && (size_t)sn + 2 < sizeof(sbuf)) {
                        memcpy(sbuf + sn, ">;", 3);
                        actual.sig = sema_intern(S, sbuf);
                    }
                }
            }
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

    /* Symtab 缓存：外部类至多解析一次；Signature 指针常驻缓存，
       递归读下一层类前不再需要手动释放。 */
    const ClassFile *cf = symtab_external_cf(current, S->classpath);
    if (!cf) return 0;

    ExtTypeMap child_map = *current_map;
    const char *sig = cf->signature_index ? cf_utf8(cf, cf->signature_index) : NULL;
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
        const char *sn = cf_cp_class_name_at(cf, cf->super_class);
        if (sn) snprintf(super_raw, sizeof(super_raw), "%s", sn);
    }

    char (*ifaces)[256] = NULL;
    ExtTypeMap *iface_maps = NULL;
    int icount = (int)cf->interfaces_count;
    if (icount > 0) {
        ifaces = calloc((size_t)icount, sizeof(*ifaces));
        iface_maps = calloc((size_t)icount, sizeof(*iface_maps));
        if (ifaces && iface_maps) {
            const char *ip = p;
            for (int i = 0; i < icount; i++) {
                const char *in = cf_cp_class_name_at(cf, cf->interfaces[i]);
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

    /* Signature 涓殑鎸囬拡鎸囧悜 ClassFile 甯搁噺姹狅紝閫掑綊璇诲彇涓嬩竴涓被鍓嶅厛閲婃斁銆?*/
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

/* 源码风格类型实参串（类 super_args / iface_args）按上下文 class_map 解析。 */
static int sema_parse_src_args_ctx(Sema *S, const char *text,
                                    const SemTypeVar *vars, int vn,
                                    const ExtTypeMap *ctx,
                                    AstTypeRef *out, int max) {
    if (!text || !out || max <= 0) return 0;
    /* 当前类自身的类型变量必须以「擦除上界 + TS; 签名」保留变量身份：
       generic_sig_parse_type 只认 class_map/method_map，顶层类没有外层映射时
       会把 TS; 当未推断变量擦成 Object。例如 <S extends AvailabilityState>
       extends PayloadApplicationEvent<S> 曾把父类 T 错绑成 Object，使
       getPayload() 返回 Object 而非 S。外层映射同名时仍以外层为准。 */
    ExtTypeMap var_map;
    if (ctx) var_map = *ctx;
    else memset(&var_map, 0, sizeof(var_map));
    for (int vi = 0; vi < vn; vi++) {
        if (!vars[vi].name[0] || ext_map_find(&var_map, vars[vi].name)) continue;
        AstTypeRef vr = ast_ty_object(sema_intern(
            S, (vars[vi].erasure && vars[vi].erasure[0])
                   ? vars[vi].erasure : "java/lang/Object"));
        char tbuf[96];
        snprintf(tbuf, sizeof(tbuf), "T%s;", vars[vi].name);
        vr.sig = sema_intern(S, tbuf);
        ext_map_put(S, &var_map, vars[vi].name, vr, 1);
    }
    int n = 0;
    const char *p = text;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *st = p;
        int depth = 0;
        while (*p) {
            if (*p == '<') depth++;
            else if (*p == '>') depth--;
            else if (*p == ',' && depth <= 0) break;
            p++;
        }
        char seg[512];
        size_t len = (size_t)(p - st);
        if (len >= sizeof(seg)) len = sizeof(seg) - 1;
        memcpy(seg, st, len);
        seg[len] = 0;
        const char *q = seg;
        char sbuf[512];
        size_t used = 0;
        sbuf[0] = 0;
        if (!sig_from_source(S, &q, vars, vn, sbuf, sizeof(sbuf), &used))
            break;
        memset(&out[n], 0, sizeof(out[n]));
        if (!generic_sig_parse_type(S, sbuf, &var_map, NULL, &out[n], NULL))
            break;
        if (out[n].cls) out[n].cls = sema_intern(S, out[n].cls);
        n++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') p++;
    }
    return n;
}

/* 本地类视图到父类/接口的泛型映射：super_args/iface_args 是源码风格文本，
   需按当前 class_map 解析后绑定到父类的形参表，再沿继承图继续走。 */
static int local_generic_map_walk(Sema *S, const char *current,
                                  const char *wanted_decl,
                                  const ExtTypeMap *current_map, int depth,
                                  ExtTypeMap *out) {
    if (!current || !wanted_decl || depth > 32) return 0;
    if (strcmp(current, wanted_decl) == 0) {
        *out = *current_map;
        return 1;
    }
    int ci = class_index(S, current);
    if (ci < 0) return 0;
    const AstClass *cl = S->classes[ci].decl;
    if (!cl) return 0;
    SemTypeVar cvars[64];
    int cn = sema_collect_class_vars(S, cl, cvars, 64);
    ExtTypeMap child = *current_map;

    int found = 0;
    if (cl->super_name && cl->super_name[0]) {
        ExtTypeMap smap;
        memset(&smap, 0, sizeof(smap));
        if (cl->super_args && cl->super_args[0]) {
            ExtTypeMap formals;
            memset(&formals, 0, sizeof(formals));
            if (ext_generic_formal_names(S, cl->super_name, &formals) &&
                formals.count > 0) {
                AstTypeRef actuals[32];
                memset(actuals, 0, sizeof(actuals));
                int an = sema_parse_src_args_ctx(S, cl->super_args, cvars, cn,
                                                 &child, actuals, 32);
                for (int i = 0; i < formals.count; i++) {
                    AstTypeRef at = (i < an)
                        ? actuals[i]
                        : ast_ty_object(sema_intern(S, "java/lang/Object"));
                    ext_map_put(S, &smap, formals.items[i].name, at, 1);
                }
            }
        }
        if (class_index(S, cl->super_name) >= 0) {
            if (local_generic_map_walk(S, cl->super_name, wanted_decl,
                                       &smap, depth + 1, out))
                found = 1;
        } else if (ext_generic_map_walk(S, cl->super_name, wanted_decl,
                                        &smap, depth + 1, out)) {
            found = 1;
        }
    }
    for (int i = 0; !found && i < cl->iface_count; i++) {
        const char *iname = cl->ifaces ? cl->ifaces[i] : NULL;
        if (!iname || !iname[0]) continue;
        ExtTypeMap imap;
        memset(&imap, 0, sizeof(imap));
        const char *itext = cl->iface_args ? cl->iface_args[i] : NULL;
        if (itext && itext[0]) {
            ExtTypeMap formals;
            memset(&formals, 0, sizeof(formals));
            if (ext_generic_formal_names(S, iname, &formals) &&
                formals.count > 0) {
                AstTypeRef actuals[32];
                memset(actuals, 0, sizeof(actuals));
                int an = sema_parse_src_args_ctx(S, itext, cvars, cn,
                                                 &child, actuals, 32);
                for (int k = 0; k < formals.count; k++) {
                    AstTypeRef at = (k < an)
                        ? actuals[k]
                        : ast_ty_object(sema_intern(S, "java/lang/Object"));
                    ext_map_put(S, &imap, formals.items[k].name, at, 1);
                }
            }
        }
        if (class_index(S, iname) >= 0) {
            if (local_generic_map_walk(S, iname, wanted_decl, &imap,
                                       depth + 1, out))
                found = 1;
        } else if (ext_generic_map_walk(S, iname, wanted_decl, &imap,
                                        depth + 1, out)) {
            found = 1;
        }
    }
    return found;
}

static int ext_generic_decl_map_with_sig(Sema *S, const char *view_owner,
                                         const char *view_sig,
                                         const char *decl_owner,
                                         ExtTypeMap *out) {
    memset(out, 0, sizeof(*out));

    /* 鎺ユ敹鑰呰嚜韬彲鑳芥槸鍙傛暟鍖栫被鍨嬶紙渚嬪鏂规硶杩斿洖鐨?Pair<String,Integer>锛夛紝
       姝ゆ椂 view_owner 鏄摝闄?raw 绫伙紝瀹炲弬淇濆瓨鍦?AstTypeRef.sig銆?*/
    if (view_owner && view_sig && *view_sig == 'L') {
        char raw[256];
        const char *args = NULL, *args_end = NULL;
        if (generic_sig_class_parts(view_sig, raw, sizeof(raw), &args,
                                    &args_end, NULL) &&
            strcmp(raw, view_owner) == 0) {
            ExtTypeMap caller_map;
            infer_local_erasure_map(S, &caller_map);
            ext_generic_bind_actuals(S, args, args_end, &caller_map,
                                     view_owner, out);
        }
    }

    if (!view_owner || !decl_owner || strcmp(view_owner, decl_owner) == 0)
        return 1;

    ExtTypeMap initial = *out;
    if (class_index(S, view_owner) >= 0)
        return local_generic_map_walk(S, view_owner, decl_owner, &initial, 0,
                                      out);
    return ext_generic_map_walk(S, view_owner, decl_owner, &initial, 0, out);
}

/* 鎶婁换鎰忓瓙绫昏鍥撅紙甯歌涓烘病鏈?Signature 瀹炲弬鐨?raw 澶栭儴瀛愮被锛夋槧灏勫埌鐩爣娉涘瀷
   鐖剁被鍨嬶紝骞堕€愬疄鍙傛墽琛屽寘鍚鏌ャ€傛棤娉曞缓绔嬪畬鏁存槧灏勬椂杩斿洖 -1锛屼氦缁欐棫鐨?raw
   缁ф壙/鏈鏌ヨ浆鎹㈤€昏緫锛岄伩鍏嶆妸鏁欏鍒囩墖璇姤鎴愮‖閿欒銆?*/
static int generic_view_assignable(const Sema *S, const char *dst_sig,
                                   const char *src_owner,
                                   const char *src_sig) {
    /* 缁ф壙鏄犲皠浼氭妸瑙ｆ瀽鍑虹殑绫诲悕/绛惧悕椹荤暀鍒?sema 涓存椂姹狅紱璋冪敤閾剧殑绫诲瀷璋撹瘝
       鏈韩淇濇寔 const锛屽疄闄?S 鍦?typecheck 闃舵濮嬬粓鍙彉銆?*/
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
    } else if (src_sig && *src_sig != 'L') {
        return -1;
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
        /* Box<? extends T>/Box<?> 鐨勫瓧娈垫槸鍙鎹曡幏锛氶櫎 null 澶栦笉鑳藉啓鍏ャ€?           ? super T 浠嶅彲鎸変笅鐣?T 鍐欏叆锛屽洜姝や笉鍦ㄦ鎷掔粷銆?*/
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

/* 娉涘瀷鏂规硶绛惧悕鏇挎崲锛氬厛鎺ㄦ柇鏂规硶鑷湁绫诲瀷鍙橀噺锛屽啀鍙犲姞澹版槑绫荤殑绫诲瀷瀹炲弬銆?   鎿﹂櫎鎻忚堪绗︿粛鐢ㄤ簬鏂规硶瑙ｆ瀽鍜屽瓧鑺傜爜锛涜繖閲屽彧缁嗗寲 sema 绫诲瀷銆?*/
static void infer_local_erasure_map(Sema *S, ExtTypeMap *out);
static int infer_match_seg(Sema *S, const char *p, const char *pe,
                           const char *s, const char *se,
                           const ExtTypeMap *class_map, ExtTypeMap *method_map,
                           const ExtTypeMap *caller_map, int depth);

static void infer_join_bound(Sema *S, ExtTypeVar *mv, AstTypeRef at);
static int infer_split_class(const char *p, const char *end, char *raw, size_t rawcap,
                             const char **ab, const char **ae);
static int infer_match_seg(Sema *S, const char *p, const char *pe,
                           const char *s, const char *se,
                           const ExtTypeMap *class_map, ExtTypeMap *method_map,
                           const ExtTypeMap *caller_map, int depth);

/* 方法引用限定符写成类型变量（如 T::getStep，T extends PushRegistryProperties）
   时，擦除为当前类或当前方法上该类型变量的上界。 */
static const char *sema_mref_var_erasure(Sema *S, const char *name) {
    if (!S || !name || !name[0]) return NULL;
    if (S->cls) {
        SemTypeVar cv[64];
        int n = sema_collect_class_vars(S, S->cls, cv, 64);
        for (int i = 0; i < n; i++)
            if (strcmp(cv[i].name, name) == 0 && cv[i].erasure)
                return cv[i].erasure;
    }
    if (S->method && S->method->type_params && S->method->type_params[0]) {
        SemTypeVar mv[64];
        int n = sema_parse_type_vars(S, S->method->type_params, mv, 64);
        for (int i = 0; i < n; i++)
            if (strcmp(mv[i].name, name) == 0 && mv[i].erasure)
                return mv[i].erasure;
    }
    return NULL;
}

static int resolve_mref_owner_binary(Sema *S, const char *src, int line,
                                     int col, char **out) {
    const char *er = sema_mref_var_erasure(S, src);
    if (er && er[0] && strcmp(er, src) != 0)
        return resolve_binary_type_name(S, er, line, col, out);
    return resolve_binary_type_name(S, src, line, col, out);
}

/* 从方法引用实参反推外部泛型方法的方法类型变量：如
   Mono.using(this::session, this::healthDetails, ...) 中，第一参
   Callable<? extends D> 的 SAM 返回类型（Callable<V> 的 V）被实参替换为
   ? extends D；用 this::session 的返回类型 ReactiveSession 与 ? extends D
   撮合即可把 D 绑定为 ReactiveSession。 */
static int infer_method_ref_arg(Sema *S, AstExpr *arg, const char *ps,
                                const char *pe, const ExtTypeMap *class_map,
                                ExtTypeMap *method_map,
                                const ExtTypeMap *caller_map) {
    if (!arg || arg->kind != AST_EX_METHOD_REF)
        return 0;
    if (arg->u.method_ref.is_ctor && !arg->u.method_ref.is_type)
        return 0;
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[MREF-INFER] enter name=%s ps=%.*s\n",
                arg->u.method_ref.name ? arg->u.method_ref.name : "-",
                (int)(pe - ps), ps);
    size_t plen = (size_t)(pe - ps);
    if (plen >= 1024) return 0;
    char pbuf[1024];
    memcpy(pbuf, ps, plen);
    pbuf[plen] = 0;
    char praw[256];
    const char *pab = NULL, *pae = NULL;
    if (!infer_split_class(pbuf, pbuf + plen, praw, sizeof(praw), &pab, &pae) ||
        !pab || !pae || pab >= pae) {
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "[MREF-INFER] split fail ps=%s praw=%s pab=%p pae=%p\n",
                    pbuf, praw, (void *)pab, (void *)pae);
        return 0;
    }
    if (praw[0] == '[') return 0;

    const ClassFile *cf = symtab_external_cf(praw, S->classpath);
    if (!cf) return 0;
    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    const char *csig = cf->signature_index ? cf_utf8(cf, cf->signature_index) : NULL;
    int fn = csig ? generic_sig_collect_formals(csig, &formals) : 0;
    const MethodInfo *smi = NULL;
    int abst = 0;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *cand = &cf->methods[i];
        if (!(cand->access_flags & ACC_ABSTRACT)) continue;
        const char *mn = cf_utf8(cf, cand->name_index);
        if (mn && (strcmp(mn, "equals") == 0 || strcmp(mn, "hashCode") == 0 ||
                   strcmp(mn, "toString") == 0))
            continue;
        abst++;
        smi = cand;
    }
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[MREF-INFER] praw=%s fn=%d abst=%d smi=%p sigidx=%d\n", praw, fn, abst, (void *)smi, smi ? (int)smi->signature_index : -1);
    if (fn <= 0 || abst != 1 || !smi || !smi->signature_index) {
        return 0;
    }
    const char *ssig = cf_utf8(cf, smi->signature_index);
    const char *sdesc = cf_utf8(cf, smi->desc_index);
    const char *rp = ssig ? strchr(ssig, ')') : NULL;
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[MREF-INFER] ssig=%s sdesc=%s rp=%p formal0=%s\n",
                ssig ? ssig : "(null)", sdesc ? sdesc : "(null)", (void *)rp,
                fn > 0 ? formals.items[0].name : "-");
    if (!rp || !sdesc) {
        return 0;
    }
    int arity = 0;
    if (sdesc[0] == '(') {
        const char *aq = sdesc + 1;
        while (*aq && *aq != ')') {
            aq = generic_sig_skip_type(aq);
            arity++;
        }
    }
    const char *seg[32];
    const char *seg_end[32];
    int sn = 0;
    const char *q = pab;
    while (q < pae && sn < 32) {
        const char *nxt = generic_arg_skip(q);
        if (!nxt || nxt <= q || nxt > pae) break;
        seg[sn] = q;
        seg_end[sn] = nxt;
        sn++;
        q = nxt;
        if (q < pae && *q == ',') q++;
    }
    char fret[1024];
    size_t fo = 0;
    int subbed = 0;
    for (const char *q2 = rp + 1; *q2 && fo + 2 < sizeof(fret);) {
        if (*q2 == 'T') {
            const char *semi = strchr(q2 + 1, ';');
            if (semi) {
                char vn[64];
                size_t vlen = (size_t)(semi - (q2 + 1));
                if (vlen < sizeof(vn)) {
                    memcpy(vn, q2 + 1, vlen);
                    vn[vlen] = 0;
                    int idx = -1;
                    for (int k = 0; k < fn && k < sn; k++) {
                        if (strcmp(formals.items[k].name, vn) == 0) {
                            idx = k;
                            break;
                        }
                    }
                    if (idx >= 0) {
                        size_t al = (size_t)(seg_end[idx] - seg[idx]);
                        if (fo + al + 1 < sizeof(fret)) {
                            memcpy(fret + fo, seg[idx], al);
                            fo += al;
                            subbed = 1;
                            q2 = semi + 1;
                            continue;
                        }
                    }
                }
            }
        }
        fret[fo++] = *q2++;
    }
    fret[fo] = 0;
    char fpar[512];
    size_t fp = 0;
    int psub = 0;
    if (ssig[0] == '(') {
        const char *q3 = ssig + 1;
        while (q3 < rp && fp + 2 < sizeof(fpar)) {
            if (*q3 == 'T') {
                const char *semi = strchr(q3 + 1, ';');
                if (semi && semi < rp) {
                    char vn[64];
                    size_t vlen = (size_t)(semi - (q3 + 1));
                    if (vlen < sizeof(vn)) {
                        memcpy(vn, q3 + 1, vlen);
                        vn[vlen] = 0;
                        int idx = -1;
                        for (int k = 0; k < fn && k < sn; k++) {
                            if (strcmp(formals.items[k].name, vn) == 0) {
                                idx = k;
                                break;
                            }
                        }
                        if (idx >= 0) {
                            size_t al = (size_t)(seg_end[idx] - seg[idx]);
                            if (fp + al + 1 < sizeof(fpar)) {
                                memcpy(fpar + fp, seg[idx], al);
                                fp += al;
                                psub = 1;
                                q3 = semi + 1;
                                continue;
                            }
                        }
                    }
                }
            }
            fpar[fp++] = *q3++;
        }
    }
    fpar[fp] = 0;
    if (!subbed && !psub) return 0;

    char *owner_alloc = NULL;
    const char *owner = NULL;
    if (arg->u.method_ref.is_type) {
        if (resolve_mref_owner_binary(S, arg->u.method_ref.type_name, arg->line,
                                     arg->col, &owner_alloc) != 0)
            return 0;
        owner = owner_alloc;
    } else {
        AstTypeRef recv_ty = type_of(S, arg->u.method_ref.receiver);
        if (S->failed || recv_ty.kind != AST_TY_OBJECT || !recv_ty.cls) {
            if (S->failed) S->failed = 0;
            return 0;
        }
        owner = recv_ty.cls;
    }
    int changed = 0;
    /* 数组构造器引用（P[]::new）作为 Function/IntFunction 等实参时，
       用数组类型 [LP; 与 SAM 返回签名中的 [TA; 撮合绑定方法类型变量。 */
    if (arg->u.method_ref.is_ctor) {
        if (owner && owner[0] == '[' && subbed) {
            ExtTypeMap tmp = *method_map;
            infer_match_seg(S, fret, fret + fo, owner, owner + strlen(owner),
                            class_map, &tmp, caller_map, 0);
            for (int k = 0; k < tmp.count; k++) {
                if (tmp.items[k].resolved == 1 &&
                    (k >= method_map->count ||
                     method_map->items[k].resolved != 1)) {
                    *method_map = tmp;
                    changed = 1;
                    break;
                }
            }
        }
        free(owner_alloc);
        return changed;
    }
    /* 未绑定方法引用（Trigger::getPriority）的接收者类型对应 SAM 的第一个形参：
       ToIntFunction<? super T> / Function<? super T,...> 中的 T 由 Trigger 绑定。 */
    if (psub && arg->u.method_ref.is_type && owner && owner[0]) {
        char osig[512];
        snprintf(osig, sizeof(osig), "L%s;", owner);
        ExtTypeMap tmp = *method_map;
        infer_match_seg(S, fpar, fpar + fp, osig, osig + strlen(osig),
                        class_map, &tmp, caller_map, 0);
        for (int k = 0; k < tmp.count; k++) {
            if (tmp.items[k].resolved == 1 &&
                (k >= method_map->count ||
                 method_map->items[k].resolved != 1)) {
                *method_map = tmp;
                changed = 1;
                break;
            }
        }
    }
    int ci = class_index(S, owner);
    if (ci < 0) {
        free(owner_alloc);
        return changed;
    }
    const AstClass *cl = S->classes[ci].decl;
    if (cl && arg->u.method_ref.name) {
        int unbound = arg->u.method_ref.is_type;
        for (int mi = 0; mi < cl->method_count; mi++) {
            const AstMethod *m = &cl->methods[mi];
            if (m->is_ctor || !m->name ||
                strcmp(m->name, arg->u.method_ref.name) != 0)
                continue;
            int expect = arity + ((unbound && !m->is_static) ? 1 : 0);
            if (m->param_count != expect) continue;
            if (m->return_type.kind == AST_TY_VOID) continue;
            char rbuf[1024];
            const char *rsig = NULL;
            if (m->return_type.sig && m->return_type.sig[0])
                rsig = m->return_type.sig;
            else if (build_type_sig(S, &m->return_type, NULL, 0, rbuf,
                                    sizeof(rbuf)) && rbuf[0])
                rsig = rbuf;
            if (!rsig) continue;
            if (getenv("CSGC_DEBUG_INFER"))
                fprintf(stderr, "[MREF-INFER] subbed=%d fret=%s rsig=%s owner=%s name=%s\n",
                        subbed, fret, rsig, owner, m->name);
            ExtTypeMap tmp = *method_map;
            infer_match_seg(S, fret, fret + fo, rsig, rsig + strlen(rsig),
                            class_map, &tmp, caller_map, 0);
            int any = 0;
            for (int k = 0; k < tmp.count; k++) {
                if (tmp.items[k].resolved == 1 &&
                    (k >= method_map->count ||
                     method_map->items[k].resolved != 1))
                    any = 1;
            }
            if (any) {
                *method_map = tmp;
                changed = 1;
            }
        }
    }
    free(owner_alloc);
    return changed;
}

/* 描述符去掉返回类型后的参数部分是否相同。协变返回的重写方法参数描述符一致。 */
static int desc_params_same(const char *a, const char *b) {
    const char *ra, *rb;
    size_t na, nb;
    if (!a || !b) return 0;
    ra = strchr(a, ')');
    rb = strchr(b, ')');
    if (!ra || !rb) return 0;
    na = (size_t)(ra - a + 1);
    nb = (size_t)(rb - b + 1);
    return na == nb && memcmp(a, b, na) == 0;
}

/* 按接收者视图把外部方法的 Signature 返回类型替换成源码类型；没有签名时退回描述符。 */
static int external_refined_return(Sema *S, const char *view_owner,
                                   const char *view_sig, const char *decl_owner,
                                   const char *desc, const char *sig,
                                   uint16_t flags, AstTypeRef *out) {
    AstMethod tmp;
    if (!out || external_desc_to_ast_method(S, desc, flags, &tmp) != 0) return 0;
    *out = tmp.return_type;
    free(tmp.params);
    if (!sig || !sig[0]) return 1;
    ExtTypeMap class_map;
    ext_generic_decl_map_with_sig(S, view_owner, view_sig, decl_owner, &class_map);
    const char *p = generic_sig_skip_formals(sig);
    if (*p != '(') return 1;
    p++;
    while (*p && *p != ')') {
        const char *next = generic_sig_skip_type(p);
        if (!next || next <= p) return 1;
        p = next;
    }
    if (*p != ')') return 1;
    p++;
    AstTypeRef refined;
    if (generic_sig_parse_type(S, p, &class_map, NULL, &refined, NULL))
        *out = refined;
    return 1;
}

static int external_return_more_specific(Sema *S, AstTypeRef cand, AstTypeRef best) {
    if (cand.kind != AST_TY_OBJECT || !cand.cls ||
        best.kind != AST_TY_OBJECT || !best.cls)
        return 0;
    if (strcmp(cand.cls, best.cls) == 0) return 0;
    return class_name_is_sub(S, cand.cls, best.cls);
}

static const char *external_name_for_desc(Sema *S, const char *owner,
                                          const char *desc) {
    const ClassFile *cf;
    if (!S || !owner || !desc) return NULL;
    cf = symtab_external_cf(owner, S->classpath);
    if (!cf) return NULL;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        const char *d = cf_utf8(cf, mi->desc_index);
        const char *nm = cf_utf8(cf, mi->name_index);
        if (d && nm && strcmp(d, desc) == 0) return nm;
    }
    return NULL;
}

static void covariant_consider_method(Sema *S, const char *view_owner,
                                      const char *view_sig, const ClassFile *cf,
                                      const char *cls_name, const MethodInfo *mi,
                                      const char *method_name,
                                      ExternalMethodHit *hit, AstMethod *m,
                                      AstTypeRef *best_ret) {
    const char *nm = cf_utf8(cf, mi->name_index);
    const char *d = cf_utf8(cf, mi->desc_index);
    const char *sig;
    AstTypeRef cand;
    if (!nm || !d || strcmp(nm, method_name) != 0) return;
    if (mi->access_flags & ACC_BRIDGE) return;
    if (((mi->access_flags & ACC_STATIC) ? 1 : 0) != hit->is_static) return;
    if (!desc_params_same(d, hit->desc)) return;
    sig = mi->signature_index ? cf_utf8(cf, mi->signature_index) : NULL;
    if (!external_refined_return(S, view_owner, view_sig, cls_name, d, sig,
                                 mi->access_flags, &cand))
        return;
    if (!external_return_more_specific(S, cand, *best_ret)) return;
    free(hit->desc);
    free(hit->signature);
    free(hit->decl_owner);
    for (int ti = 0; ti < hit->throws_count; ti++) free(hit->throws_names[ti]);
    free(hit->throws_names);
    hit->desc = dup_text(d);
    hit->signature = sig ? dup_text(sig) : NULL;
    hit->decl_owner = dup_text(cls_name);
    hit->throws_names = NULL;
    hit->throws_count = 0;
    if (mi->throws_count > 0) {
        hit->throws_names = calloc((size_t)mi->throws_count, sizeof(char *));
        if (hit->throws_names) {
            for (uint16_t ti = 0; ti < mi->throws_count; ti++) {
                const char *en = cf_cp_class_name_at(cf, mi->throws_types[ti]);
                hit->throws_names[ti] = en ? dup_text(en) : NULL;
            }
            hit->throws_count = mi->throws_count;
        }
    }
    hit->flags = mi->access_flags;
    hit->access = ast_access_from_flags(mi->access_flags);
    hit->is_varargs = (mi->access_flags & ACC_VARARGS) ? 1 : 0;
    hit->is_interface_owner = (cf->access_flags & ACC_INTERFACE) ? 1 : 0;
    hit->owner_flags = cf->access_flags;
    m->return_type = cand;
    *best_ret = cand;
}

static void covariant_walk(Sema *S, const char *view_owner, const char *view_sig,
                           const char *cls_name, const char *method_name,
                           ExternalMethodHit *hit, AstMethod *m,
                           AstTypeRef *best_ret, int depth) {
    const ClassFile *cf;
    if (depth > 32 || !cls_name || !cls_name[0]) return;
    cf = symtab_external_cf(cls_name, S->classpath);
    if (!cf) return;
    for (uint16_t i = 0; i < cf->methods_count; i++)
        covariant_consider_method(S, view_owner, view_sig, cf, cls_name,
                                  &cf->methods[i], method_name, hit, m, best_ret);
    const char *sn = cf_cp_class_name_at(cf, cf->super_class);
    if (sn && sn[0] && strcmp(sn, cls_name) != 0)
        covariant_walk(S, view_owner, view_sig, sn, method_name, hit, m,
                       best_ret, depth + 1);
    for (uint16_t k = 0; k < cf->interfaces_count; k++) {
        const char *in = cf_cp_class_name_at(cf, cf->interfaces[k]);
        if (in && in[0] && strcmp(in, cls_name) != 0)
            covariant_walk(S, view_owner, view_sig, in, method_name, hit, m,
                           best_ret, depth + 1);
    }
}

/* 同一参数签名存在多个协变返回时，选用源码返回类型最具体的声明。
   例如 CreateBucketRequest.Builder.build() 的描述符可能是 S3Request，
   但经 CopyableBuilder 映射后的源码返回类型是 CreateBucketRequest。 */
static void prefer_covariant_external_return(Sema *S, const char *view_owner,
                                             const char *view_sig,
                                             ExternalMethodHit *hit,
                                             AstMethod *m) {
    const char *start;
    const char *method_name;
    AstTypeRef best;
    if (!S || !hit || !m || !hit->desc || !hit->decl_owner) return;
    method_name = external_name_for_desc(S, hit->decl_owner, hit->desc);
    if (!method_name) return;
    if (!external_refined_return(S, view_owner, view_sig, hit->decl_owner,
                                 hit->desc, hit->signature, hit->flags, &best))
        return;
    start = (view_owner && view_owner[0]) ? view_owner : hit->decl_owner;
    covariant_walk(S, start, view_sig, start, method_name, hit, m, &best, 0);
}

/* 显式方法类型实参按声明顺序绑定方法类型变量，覆盖随后的实参推断。 */
static void bind_explicit_method_type_args(Sema *S, ExtTypeMap *method_map) {
    if (!S || !method_map || method_map->count == 0) return;
    const char *text = S->explicit_method_type_args;
    if (!text || !text[0]) return;
    SemTypeVar vars[128];
    int vn = 0;
    if (S->cls) vn = sema_collect_class_vars(S, S->cls, vars, 128);
    if (S->method && S->method->type_params && vn < 128)
        vn += sema_parse_type_vars(S, S->method->type_params, vars + vn,
                                   128 - vn);
    AstTypeRef actuals[32];
    memset(actuals, 0, sizeof(actuals));
    int an = sema_parse_src_arg_types(S, text, vars, vn, actuals, 32);
    int n = an < method_map->count ? an : method_map->count;
    for (int i = 0; i < n; i++) {
        method_map->items[i].type = actuals[i];
        if (method_map->items[i].type.cls)
            method_map->items[i].type.cls =
                sema_intern(S, method_map->items[i].type.cls);
        method_map->items[i].resolved = 1;
        method_map->items[i].wildcard = 0;
    }
}

static void ext_generic_apply_method_ex(Sema *S, const ExternalMethodHit *hit,
                                        const char *view_owner,
                                        const char *view_sig,
                                        AstExpr **args, int argc, AstMethod *m,
                                        const ExtTypeMap *forced) {
    if (hit && m)
        prefer_covariant_external_return(S, view_owner, view_sig,
                                         (ExternalMethodHit *)hit, m);
    if (!hit || !hit->signature || !m) return;

    ExtTypeMap class_map;
    ext_generic_decl_map_with_sig(S, view_owner, view_sig,
                                  hit->decl_owner, &class_map);

    ExtTypeMap method_map;
    memset(&method_map, 0, sizeof(method_map));
    const char *p = hit->signature;
    generic_sig_collect_formals(p, &method_map);
    for (int mi = 0; mi < method_map.count; mi++)
        ext_map_remove_name(&class_map, method_map.items[mi].name);
    p = generic_sig_skip_formals(p);

    /* 澶氭€?lambda/鏂规硶寮曠敤瀹炲弬鍦ㄩ杞鏌ュ悗鎵嶈兘鍙嶅悜纭畾宓屽杩斿洖鍙橀噺锛?       浜屾瑙ｆ瀽鏃剁敤 forced 瑕嗙洊杩欎簺鏂规硶鑷湁鍙橀噺銆?*/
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
    const char *params_end = p;
    p++;

    for (int i = 0; i < n && i < argc; i++) {
        char var[64];
        if (!generic_sig_var_name(param_sig[i], var, sizeof(var))) continue;
        /* 绫荤被鍨嬪彉閲忕敱鎺ユ敹鑰呯鍚嶆槧灏勶紝涓嶈兘琚疄鍙傛帹鏂垚鏂规硶鑷湁鍙橀噺锛?           鍚﹀垯 Box<? extends String>.set(x) 浼氭寜 String 褰㈠弬鏀捐銆?*/
        if (ext_map_find(&class_map, var)) continue;
        AstExpr *arg = args[i];
        if (!arg || is_poly_expr(arg) || !is_ref_type(arg->ty) ||
            arg->kind == AST_EX_NULL ||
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
            infer_join_bound(S, bound, arg->ty);
        }
    }

    /* 嵌套类型实参推断：形参 List<T> / Class<T> / Map<K,V> 等经实参签名递归
       匹配绑定方法类型变量；直接形参 T 的绑定仍由上面的快路径完成。 */
    if (method_map.count > 0) {
        ExtTypeMap caller_map;
        infer_local_erasure_map(S, &caller_map);
        for (int i = 0; i < n && i < argc; i++) {
            const char *pv = param_sig[i];
            const char *pve = (i + 1 < n) ? param_sig[i + 1] : params_end;
            int ai_first = i, ai_last = i;
            if (hit->is_varargs && i == n - 1) {
                if (*pv != '[') continue;
                /* 单实参既可能是 T[] 整体（argc==n）也可能是单个元素
                   （Arrays.asList(x)）：只有实参本身是数组类型时才保留
                   [T 形参，否则按元素剥离一层数组做 T 推断。 */
                int arg_is_array =
                    argc == n && args[i] &&
                    ast_ty_element(args[i]->ty).kind != AST_TY_VOID;
                if (argc != n || !arg_is_array) {
                    pv++;
                    ai_last = argc - 1;   /* 所有打包的尾随实参都参与 T 推断 */
                }
            }
            for (int ai = ai_first; ai <= ai_last; ai++) {
                AstExpr *arg = args[ai];
                if (!arg || arg->kind == AST_EX_NULL || is_poly_expr(arg) || !arg->ty.kind || arg->ty.kind == AST_TY_VOID) continue;
                char abuf[1024];
                const char *asig = NULL;
                if (arg->ty.sig && arg->ty.sig[0]) {
                    asig = arg->ty.sig;
                } else if (build_type_sig(S, &arg->ty, NULL, 0, abuf,
                                          sizeof(abuf)) && abuf[0]) {
                    asig = abuf;
                }
                if (!asig || !asig[0]) continue;
                const char *ae = asig + strlen(asig);
                if (getenv("CSGC_DEBUG_INFER"))
                    fprintf(stderr, "DEBUG_INFER hit=%s i=%d pv=%.*s argkind=%d argsig=%s type_args=%s\n",
                            hit->signature ? hit->signature : "?", i, (int)(pve - pv), pv,
                            (int)arg->ty.kind, asig,
                            arg->ty.type_args ? arg->ty.type_args : "(null)");
                infer_match_seg(S, pv, pve, asig, ae, &class_map, &method_map,
                                &caller_map, 0);
                if (getenv("CSGC_DEBUG_INFER"))
                    for (int mi = 0; mi < method_map.count; mi++)
                        fprintf(stderr, "  binding %s resolved=%d wild=%c sig=%s cls=%s\n",
                                method_map.items[mi].name, method_map.items[mi].resolved,
                                method_map.items[mi].wildcard ? method_map.items[mi].wildcard : '-',
                                method_map.items[mi].type.sig ? method_map.items[mi].type.sig : "(null)",
                                method_map.items[mi].type.cls ? method_map.items[mi].type.cls : "(null)");
            }
        }
    }

    /* 多态方法引用实参可反推方法类型变量（如 Mono.using(this::session, ...)
       由 session 的返回类型确定 D），须在形参替换之前完成。 */
    if (method_map.count > 0 && args) {
        ExtTypeMap mr_caller_map;
        infer_local_erasure_map(S, &mr_caller_map);
        for (int i = 0; i < n && i < argc; i++) {
            if (!args[i] || args[i]->kind != AST_EX_METHOD_REF) continue;
            const char *pve = (i + 1 < n) ? param_sig[i + 1] : params_end;
            infer_method_ref_arg(S, args[i], param_sig[i], pve, &class_map,
                                 &method_map, &mr_caller_map);
        }
    }

    /* forced 变量由 lambda/方法引用返回类型反向推出，是具体类型；不能再被
       实参签名里的通配符改写，否则返回签名会泄漏 ? extends/? super。 */
    if (forced && method_map.count > 0) {
        for (int fi = 0; fi < forced->count; fi++) {
            const ExtTypeVar *in = &forced->items[fi];
            if (!in->resolved) continue;
            for (int mi = 0; mi < method_map.count; mi++) {
                if (strcmp(method_map.items[mi].name, in->name) == 0) {
                    method_map.items[mi].type = in->type;
                    if (method_map.items[mi].type.cls)
                        method_map.items[mi].type.cls =
                            sema_intern(S, method_map.items[mi].type.cls);
                    method_map.items[mi].resolved = 1;
                    method_map.items[mi].wildcard = 0;
                    break;
                }
            }
        }
    }

    /* 显式类型实参优先于推断结果，例如 redisTemplate.<HK, HV>opsForHash()。 */
    bind_explicit_method_type_args(S, &method_map);

    for (int i = 0; i < n; i++) {
        AstTypeRef refined;
        /* 仅对普通（非 lambda/方法引用）实参，把形参里的未绑定方法类型变量
           按未知通配捕获处理（如 collect 的 A），避免 Collector<T,?,C> 不变失配；
           多态实参需要保持未绑定让目标函数式接口完成推断。 */
        ExtTypeMap param_map = method_map;
        int poly_arg = (args && i < argc && args[i] &&
                        (is_poly_expr(args[i]) ||
                         args[i]->kind == AST_EX_METHOD_REF ||
                         args[i]->kind == AST_EX_LAMBDA));
        if (!poly_arg) {
            for (int mi = 0; mi < param_map.count; mi++) {
                if (param_map.items[mi].resolved == 0) {
                    param_map.items[mi].type =
                        ast_ty_object(sema_intern(S, "java/lang/Object"));
                    param_map.items[mi].resolved = 1;
                    param_map.items[mi].wildcard = '*';
                }
            }
        }
        if (generic_sig_parse_type(S, param_sig[i], &class_map, &param_map,
                                   &refined, NULL)) {
            int capture_arg = -1;
            char capture = generic_param_capture_info(
                param_sig[i], &class_map, &param_map, 0, &capture_arg);
            if (capture) {
                refined.wildcard_write_denied = 1;
                refined.capture_variance = capture;
                refined.capture_arg_index = capture_arg;
            }
            m->params[i].type = refined;
            if (getenv("CSGC_DEBUG_INFER"))
                fprintf(stderr, "[PARAM-REFINE] i=%d ps=%s refined cls=%s sig=%s\n",
                        i, param_sig[i] ? param_sig[i] : "-", refined.cls ? refined.cls : "-",
                        refined.sig ? refined.sig : "-");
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

/* 目标类型驱动外部泛型静态调用的推断：如 Collection<String> c 位置上的
   Collections.emptyList()，把返回类型签名与期望类型签名撮合，绑定方法类型变量
   后重新计算调用返回类型。仅改写 call->ty，擦除描述符不变。 */
static int infer_split_class(const char *p, const char *end,
                             char *raw, size_t rawcap,
                             const char **ab, const char **ae);
static int infer_match_args(Sema *S, const char *p, const char *pe,
                            const char *s, const char *se,
                            const ExtTypeMap *class_map, ExtTypeMap *method_map,
                            const ExtTypeMap *caller_map, int depth);
/* 判断形参签名中的类型变量 vname 是否与实参签名中对应位置的通配符
   （Class<?> 等）匹配；目标类型绑定不能覆盖这种捕获通配实参。 */
static int sig_var_sees_wildcard(const char *p, const char *pe,
                                 const char *a, const char *ae,
                                 const char *vname) {
    while (p < pe && *p == '[') { p++; if (a < ae && *a == '[') a++; }
    if (p >= pe || a >= ae) return 0;
    if (*p == '+' || *p == '-') p++;
    if (p >= pe) return 0;
    if (*p == 'T') {
        char pv[64];
        if (!generic_sig_var_name(p, pv, sizeof(pv)) || strcmp(pv, vname) != 0)
            return 0;
        return *a == '*' || *a == '+' || *a == '-';
    }
    if (*p != 'L' || *a != 'L') return 0;
    char pbuf[1024], abuf[1024];
    size_t pn = (size_t)(pe - p);
    size_t an = (size_t)(ae - a);
    if (pn >= sizeof(pbuf) || an >= sizeof(abuf)) return 0;
    memcpy(pbuf, p, pn); pbuf[pn] = 0;
    memcpy(abuf, a, an); abuf[an] = 0;
    char praw[256], araw[256];
    const char *pa = NULL, *pae = NULL, *aa = NULL, *aae = NULL;
    if (!generic_sig_class_parts(pbuf, praw, sizeof(praw), &pa, &pae, NULL) ||
        !generic_sig_class_parts(abuf, araw, sizeof(araw), &aa, &aae, NULL) ||
        !pa || !pae || !aa || !aae || strcmp(praw, araw) != 0)
        return 0;
    const char *q = pa, *r = aa;
    while (q < pae && r < aae) {
        const char *qnext = generic_arg_skip(q);
        const char *rnext = generic_arg_skip(r);
        if (!qnext || qnext <= q || qnext > pae ||
            !rnext || rnext <= r || rnext > aae)
            return 0;
        if (sig_var_sees_wildcard(q, qnext, r, rnext, vname)) return 1;
        q = qnext;
        r = rnext;
        if (q < pae && *q == ',') q++;
        if (r < aae && *r == ',') r++;
    }
    return 0;
}

/* 用外层目标类型绑定外部泛型方法的返回类型变量（如 Stream.collect 的 R），
   使后续形参替换与实参（Collector 等）按目标类型定型。 */
static int ext_generic_expected_map(Sema *S, const ExternalMethodHit *hit,
                                    const char *owner, const char *view_sig,
                                    AstTypeRef expected, ExtTypeMap *method_map,
                                    AstExpr **args, int argc) {
    memset(method_map, 0, sizeof(*method_map));
    if (!S || !hit || !hit->signature || expected.kind == AST_TY_VOID)
        return 0;
    generic_sig_collect_formals(hit->signature, method_map);
    if (method_map->count == 0) return 0;
    ExtTypeMap class_map;
    memset(&class_map, 0, sizeof(class_map));
    ext_generic_decl_map_with_sig(S, owner, view_sig, hit->decl_owner,
                                  &class_map);
    for (int i = 0; i < method_map->count; i++)
        ext_map_remove_name(&class_map, method_map->items[i].name);
    const char *p = generic_sig_skip_formals(hit->signature);
    if (*p != '(') return 0;
    p++;
    while (*p && *p != ')') p = generic_sig_skip_type(p);
    if (*p != ')') return 0;
    p++;
    const char *rsig = p;
    if (!rsig[0]) return 0;
    char ebuf[1024];
    const char *esig = (expected.sig && expected.sig[0]) ? expected.sig : NULL;
    if (!esig &&
        build_type_sig(S, &expected, NULL, 0, ebuf, sizeof(ebuf)) && ebuf[0])
        esig = ebuf;
    if (!esig) return 0;
    ExtTypeMap caller_map;
    memset(&caller_map, 0, sizeof(caller_map));
    infer_local_erasure_map(S, &caller_map);
    char rraw[256], eraw[256];
    const char *rab = NULL, *rae = NULL, *eab = NULL, *eae = NULL;
    const char *re = rsig + strlen(rsig), *ee = esig + strlen(esig);
    if (infer_split_class(rsig, re, rraw, sizeof(rraw), &rab, &rae) &&
        infer_split_class(esig, ee, eraw, sizeof(eraw), &eab, &eae) &&
        rab && rae && eab && eae && rab < rae && eab < eae) {
        infer_match_args(S, rab, rae, eab, eae, &class_map, method_map,
                         &caller_map, 0);
    } else {
        infer_match_seg(S, rsig, re, esig, ee, &class_map, method_map,
                        &caller_map, 0);
    }
    /* 返回类型就是裸方法类型变量且存在可反推它的 lambda/方法引用实参时，
       不能用外层赋值目标提前锁死该变量（例如 mapPoly(x -> x.length()) 应先从
       lambda 推出 Integer，再由赋值检查报 assignment type mismatch）。 */
    if (args && argc > 0) {
        char ret_var[64];
        if (generic_sig_var_name(rsig, ret_var, sizeof(ret_var))) {
            const char *sp = generic_sig_skip_formals(hit->signature);
            if (*sp == '(') sp++;
            int pn = 0;
            const char *ps[32];
            while (sp && *sp && *sp != ')' && pn < 32) {
                ps[pn++] = sp;
                sp = generic_sig_skip_type(sp);
            }
            for (int ai = 0; ai < argc && ai < pn; ai++) {
                AstExpr *arg = args[ai];
                if (!arg || (!is_poly_expr(arg) &&
                             arg->kind != AST_EX_METHOD_REF &&
                             arg->kind != AST_EX_LAMBDA))
                    continue;
                char pv[64];
                int adepth = 0;
                if (!generic_sig_last_type_var(ps[ai], pv, sizeof(pv), &adepth) ||
                    adepth != 0 || strcmp(pv, ret_var) != 0)
                    continue;
                ExtTypeVar *mv = (ExtTypeVar *)ext_map_find(method_map, ret_var);
                if (mv) { mv->resolved = 0; mv->wildcard = 0; }
                break;
            }
        }
    }
    /* 无名通配符目标（BindResult<?>）或 Object 目标不提供具体类型实参约束，
       不能覆盖从实参推断出的更具体绑定；还原为未绑定后由常规实参推断决定。 */
    if (strchr(esig, '*') || strcmp(esig, "Ljava/lang/Object;") == 0) {
        for (int i = 0; i < method_map->count; i++) {
            ExtTypeVar *mv = &method_map->items[i];
            if (mv->resolved != 1) continue;
            if (mv->type.sig && strcmp(mv->type.sig, "Ljava/lang/Object;") != 0)
                continue;
            if (mv->type.cls && strcmp(mv->type.cls, "java/lang/Object") != 0)
                continue;
            mv->resolved = 0;
            mv->wildcard = 0;
        }
    }
    /* 实参本身是 Class<?> 这类通配捕获时，类型变量由实参捕获决定，
       外层目标类型不能覆盖成具体类型（否则 Class<Condition> 会拒绝 Class<?>）。 */
    if (args && argc > 0 && method_map->count > 0) {
        const char *ps[32];
        int pn = 0;
        const char *sp = generic_sig_skip_formals(hit->signature);
        if (*sp == '(') {
            sp++;
            while (*sp && *sp != ')' && pn < 32) {
                ps[pn++] = sp;
                sp = generic_sig_skip_type(sp);
            }
        }
        for (int mi = 0; mi < method_map->count; mi++) {
            ExtTypeVar *mv = &method_map->items[mi];
            if (mv->resolved != 1) continue;
            for (int ai = 0; ai < argc && ai < pn; ai++) {
                AstExpr *arg = args[ai];
                if (!arg || arg->kind == AST_EX_NULL || is_poly_expr(arg) ||
                    arg->kind == AST_EX_METHOD_REF ||
                    arg->kind == AST_EX_LAMBDA || !arg->ty.kind ||
                    arg->ty.kind == AST_TY_VOID)
                    continue;
                char abuf[1024];
                const char *asig = (arg->ty.sig && arg->ty.sig[0])
                                       ? arg->ty.sig : NULL;
                if (!asig && build_type_sig(S, &arg->ty, NULL, 0, abuf,
                                            sizeof(abuf)) && abuf[0])
                    asig = abuf;
                if (!asig) continue;
                const char *pe = (ai + 1 < pn) ? ps[ai + 1]
                                               : strchr(ps[ai], ')');
                if (!pe || pe <= ps[ai]) continue;
                const char *pz = pe;
                while (pz > ps[ai] &&
                       (pz[-1] == '*' || pz[-1] == '+' || pz[-1] == '-'))
                    pz--;
                if (sig_var_sees_wildcard(ps[ai], pe, asig,
                                          asig + strlen(asig), mv->name)) {
                    mv->resolved = 0;
                    mv->wildcard = 0;
                    break;
                }
            }
        }
    }
    for (int i = 0; i < method_map->count; i++)
        if (method_map->items[i].resolved == 1) return 1;
    return 0;
}

static int poly_arg_more_specific(Sema *S, AstTypeRef old_ty,
                                  AstTypeRef new_ty) {
    char ob[1024], nb[1024];
    const char *os = old_ty.sig && old_ty.sig[0] ? old_ty.sig : NULL;
    const char *ns = new_ty.sig && new_ty.sig[0] ? new_ty.sig : NULL;
    if (!os && build_type_sig(S, &old_ty, NULL, 0, ob, sizeof(ob)) && ob[0])
        os = ob;
    if (!ns && build_type_sig(S, &new_ty, NULL, 0, nb, sizeof(nb)) && nb[0])
        ns = nb;
    if (!ns || !ns[0]) return 0;
    if (!os || !os[0]) return 1;
    int oc = 0, nc = 0;
    for (const char *p = os; (p = strstr(p, "java/lang/Object")) != NULL; p++)
        oc++;
    for (const char *p = ns; (p = strstr(p, "java/lang/Object")) != NULL; p++)
        nc++;
    return nc < oc;
}

static int local_generic_apply_method(Sema *S, const AstClass *cl,
                                      const char *view_sig,
                                      AstExpr **args, int argc,
                                      const AstMethod *decl,
                                      AstMethod *out,
                                      const ExtTypeMap *forced);

static int retype_external_call_with_expected(Sema *S, AstExpr *call,
                                              AstTypeRef expected,
                                              AstTypeRef *out) {
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "RETYPE_ENTER kind=%d owner=%s decl=%s name=%s\n", call ? (int)call->kind : -1,
                call && call->u.call.owner ? call->u.call.owner : "-",
                call && call->u.call.decl_owner ? call->u.call.decl_owner : "-",
                call && call->u.call.name ? call->u.call.name : "-");
    if (!S || !call || call->kind != AST_EX_CALL || !out) return 0;
    if ((!call->u.call.owner && !call->u.call.decl_owner) ||
        !call->u.call.name || !call->u.call.desc)
        return 0;
    const char *owner = call->u.call.decl_owner ? call->u.call.decl_owner
                                                : call->u.call.owner;
    const char *name = call->u.call.name;
    int lci = class_index(S, owner);
    char ebuf[1024];
    const char *esig = NULL;
    if (expected.sig && expected.sig[0]) {
        esig = expected.sig;
    } else {
        AstTypeRef etmp = expected;
        if (build_type_sig(S, &etmp, NULL, 0, ebuf, sizeof(ebuf)) && ebuf[0])
            esig = ebuf;
    }
    if (!esig || !esig[0]) return 0;
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "RETYPE esig=%s desc=%s\n", esig, call->u.call.desc);

    if (lci >= 0) {
        const AstClass *cl = S->classes[lci].decl;
        const AstMethod *decl = NULL;
        for (int mi2 = 0; cl && mi2 < cl->method_count; mi2++) {
            const AstMethod *m = &cl->methods[mi2];
            if (!m->generic_sig || !m->name || strcmp(m->name, name) != 0)
                continue;
            char *md = build_ast_descriptor((Sema *)S, m);
            int same = md && strcmp(md, call->u.call.desc) == 0;
            free(md);
            if (same) { decl = m; break; }
        }
        if (!decl || !decl->generic_sig) return 0;
        const char *msig = decl->generic_sig;
        ExtTypeMap class_map, method_map, caller_map;
        memset(&class_map, 0, sizeof(class_map));
        memset(&method_map, 0, sizeof(method_map));
        memset(&caller_map, 0, sizeof(caller_map));
        generic_sig_collect_formals(msig, &method_map);
        /* 非泛型方法（无方法类型变量）的返回类型由 type_of 正常得出；
           这里若按目标类型重推，会把类类型变量返回值（如 O extends Number
           的方法返回 O）按 receiver-less 视图擦成 Object。 */
        if (method_map.count == 0) return 0;
        const char *p = generic_sig_skip_formals(msig);
        if (*p != '(') return 0;
        p++;
        while (*p && *p != ')') p = generic_sig_skip_type(p);
        if (*p != ')') return 0;
        p++;
        const char *rsig = p;
        if (!rsig[0]) return 0;
        infer_local_erasure_map(S, &caller_map);
        {
            char rraw[256], eraw[256];
            const char *rab = NULL, *rae = NULL, *eab = NULL, *eae = NULL;
            const char *re = rsig + strlen(rsig), *ee = esig + strlen(esig);
            if (infer_split_class(rsig, re, rraw, sizeof(rraw), &rab, &rae) &&
                infer_split_class(esig, ee, eraw, sizeof(eraw), &eab, &eae) &&
                rab && rae && eab && eae && rab < rae && eab < eae)
                infer_match_args(S, rab, rae, eab, eae, &class_map,
                                 &method_map, &caller_map, 0);
            else
                infer_match_seg(S, rsig, re, esig, ee, &class_map, &method_map,
                                &caller_map, 0);
        }
        int all_bound = 1;
        for (int mi2 = 0; mi2 < method_map.count; mi2++) {
            if (method_map.items[mi2].resolved == 1) continue;
            char needle[96];
            snprintf(needle, sizeof(needle), "T%s;",
                     method_map.items[mi2].name);
            if (strstr(rsig, needle)) { all_bound = 0; break; }
        }
        if (!all_bound) return 0;
        AstMethod tmp;
        memset(&tmp, 0, sizeof(tmp));
        const char *view_sig = NULL;
        if (call->u.call.receiver && call->u.call.receiver->ty.sig)
            view_sig = call->u.call.receiver->ty.sig;
        if (local_generic_apply_method(S, cl, view_sig, call->u.call.args,
                                       call->u.call.arg_count, decl, &tmp,
                                       &method_map) != 0)
            return 0;
        AstTypeRef nt = tmp.return_type;
        free(tmp.params);
        if (nt.kind == AST_TY_VOID) return 0;
        *out = nt;
        return 1;
    }

    /* Symtab 缓存：外部 owner 类至多解析一次；命中方法的泛型签名
       仍按原逻辑立刻 dup 为 msig_copy（下游自有、照旧释放）。 */
    const ClassFile *cf = symtab_external_cf(owner, S->classpath);
    if (!cf) return 0;
    const MethodInfo *mi = NULL;
    const char *msig = NULL;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *cand = &cf->methods[i];
        const char *mn = cf_utf8(cf, cand->name_index);
        const char *ds = cf_utf8(cf, cand->desc_index);
        if (mn && ds && strcmp(mn, name) == 0 &&
            strcmp(ds, call->u.call.desc) == 0) {
            mi = cand;
            if (cand->signature_index)
                msig = cf_utf8(cf, cand->signature_index);
            break;
        }
    }
    uint16_t flags = mi ? mi->access_flags : 0;
    char *msig_copy = msig ? dup_text(msig) : NULL;
    msig = msig_copy;
    if (!mi || !msig) { if (getenv("CSGC_DEBUG_ARGS")) fprintf(stderr, "RETYPE no-method mi=%p msig=%s\n", (void*)mi, msig ? msig : "-"); free(msig_copy); return 0; }

    ExtTypeMap class_map, method_map, caller_map;
    memset(&class_map, 0, sizeof(class_map));
    memset(&method_map, 0, sizeof(method_map));
    memset(&caller_map, 0, sizeof(caller_map));
    generic_sig_collect_formals(msig, &method_map);
    const char *recv_sig = NULL;
    const char *recv_owner = owner;
    if (call->u.call.receiver) {
        if (call->u.call.receiver->ty.sig &&
            call->u.call.receiver->ty.sig[0])
            recv_sig = call->u.call.receiver->ty.sig;
        if (call->u.call.receiver->ty.kind == AST_TY_OBJECT &&
            call->u.call.receiver->ty.cls)
            recv_owner = call->u.call.receiver->ty.cls;
    }
    ext_generic_decl_map_with_sig(S, recv_owner, recv_sig, owner,
                                  &class_map);
    for (int mi2 = 0; mi2 < method_map.count; mi2++)
        ext_map_remove_name(&class_map, method_map.items[mi2].name);
    const char *p = generic_sig_skip_formals(msig);
    if (*p != '(') { free(msig_copy); return 0; }
    p++;
    while (*p && *p != ')') p = generic_sig_skip_type(p);
    if (*p != ')') { free(msig_copy); return 0; }
    p++;
    const char *rsig = p;
    if (!rsig[0]) { free(msig_copy); return 0; }
    infer_local_erasure_map(S, &caller_map);
    {
        char rraw[256], eraw[256];
        const char *rab = NULL, *rae = NULL, *eab = NULL, *eae = NULL;
        const char *re = rsig + strlen(rsig), *ee = esig + strlen(esig);
        if (infer_split_class(rsig, re, rraw, sizeof(rraw), &rab, &rae) &&
            infer_split_class(esig, ee, eraw, sizeof(eraw), &eab, &eae) &&
            rab && rae && eab && eae && rab < rae && eab < eae) {
            /* 期望类型通常是返回类型的父接口（List<T> ↔ Collection<String>），
               直接按实参位撮合。 */
            infer_match_args(S, rab, rae, eab, eae, &class_map, &method_map,
                             &caller_map, 0);
        } else {
            infer_match_seg(S, rsig, re, esig, ee, &class_map, &method_map,
                            &caller_map, 0);
        }
    }
    if (getenv("CSGC_DEBUG_ARGS")) {
        fprintf(stderr, "RETYPE msig=%s rsig=%s bindings=%d\n", msig, rsig, method_map.count);
        for (int bi = 0; bi < method_map.count; bi++)
            fprintf(stderr, "  bind %s resolved=%d cls=%s sig=%s\n",
                    method_map.items[bi].name, method_map.items[bi].resolved,
                    method_map.items[bi].type.cls ? method_map.items[bi].type.cls : "-",
                    method_map.items[bi].type.sig ? method_map.items[bi].type.sig : "-");
    }
    int all_bound = 1;
    for (int mi2 = 0; mi2 < method_map.count; mi2++) {
        if (method_map.items[mi2].resolved != 1) {
            /* 只有出现在返回类型里的变量必须已由目标类型推断；其余未绑定
               变量（如 collect 的中间累加类型 A）擦除为 Object 即可。 */
            char needle[96];
            snprintf(needle, sizeof(needle), "T%s;", method_map.items[mi2].name);
            if (strstr(rsig, needle)) {
                all_bound = 0;
                break;
            }
        }
    }
    if (!all_bound) { free(msig_copy); return 0; }

    ExternalMethodHit hit;
    memset(&hit, 0, sizeof(hit));
    hit.desc = dup_text(call->u.call.desc);
    hit.signature = dup_text(msig);
    hit.decl_owner = dup_text(owner);
    hit.flags = flags;
    hit.is_static = (flags & ACC_STATIC) ? 1 : 0;
    hit.is_varargs = (flags & ACC_VARARGS) ? 1 : 0;
    hit.is_interface_owner = (flags & ACC_INTERFACE) ? 1 : 0;
    hit.owner_flags = flags;
    free(msig_copy);
    msig_copy = NULL;
    if (!hit.desc || !hit.signature || !hit.decl_owner) {
        free(hit.desc);
        free(hit.signature);
        free(hit.decl_owner);
        return 0;
    }
    AstMethod tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (external_desc_to_ast_method(S, hit.desc, flags, &tmp) != 0) {
        free(hit.desc);
        free(hit.signature);
        free(hit.decl_owner);
        return 0;
    }
    ext_generic_apply_method_ex(S, &hit, recv_owner, recv_sig,
                                call->u.call.args,
                                call->u.call.arg_count, &tmp, &method_map);
    /* 延迟定型的外部调用：先拿目标绑定后的形参给 lambda/方法引用实参定型。 */
    for (int ai = 0; ai < call->u.call.arg_count && ai < tmp.param_count; ai++) {
        AstExpr *a = call->u.call.args[ai];
        if (!a || !is_poly_expr(a)) continue;
        int need_retype = 0;
        if (a->ty.kind == AST_TY_VOID) need_retype = 1;
        else if (a->kind == AST_EX_METHOD_REF &&
                 poly_arg_more_specific(S, a->ty, tmp.params[ai].type))
            need_retype = 1;
        if (!need_retype) continue;
        type_of_expected(S, a, tmp.params[ai].type);
        if (S->failed) {
            free(tmp.params);
            free(tmp.throws_names);
            free(hit.desc);
            free(hit.signature);
            free(hit.decl_owner);
            return 0;
        }
    }
    /* 目标类型推断不能压过实参已经确定的类型：若以目标绑定后的形参与
       已定型实参不兼容，放弃这次重推，保留调用自身的推断结果。 */
    int retype_args_ok = 1;
    for (int ai = 0; ai < call->u.call.arg_count && ai < tmp.param_count; ai++) {
        AstExpr *a = call->u.call.args[ai];
        if (!a || a->ty.kind == AST_TY_VOID || !is_poly_expr(a)) continue;
        if (!invocation_arg_compatible(S, tmp.params[ai].type, a->ty)) {
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "RETYPE-ARG-REJECT name=%s ai=%d param=%s/%s argty=%s/%s kind=%d\n",
                        name, ai,
                        tmp.params[ai].type.cls ? tmp.params[ai].type.cls : "-",
                        tmp.params[ai].type.sig ? tmp.params[ai].type.sig : "-",
                        a->ty.cls ? a->ty.cls : "-",
                        a->ty.sig ? a->ty.sig : "-", (int)a->kind);
            retype_args_ok = 0;
            break;
        }
    }
    if (!retype_args_ok) {
        free(tmp.params);
        free(tmp.throws_names);
        free(hit.desc);
        free(hit.signature);
        free(hit.decl_owner);
        return 0;
    }
    if (call->u.call.invoke_kind == 0) {
        free(call->u.call.desc);
        call->u.call.desc = dup_text(hit.desc);
        if (!call->u.call.decl_owner)
            call->u.call.decl_owner = dup_text(owner);
        call->u.call.owner_iface = hit.is_interface_owner;
        if (hit.is_static)
            call->u.call.invoke_kind = AST_CALL_STATIC;
        else if (hit.is_interface_owner)
            call->u.call.invoke_kind = AST_CALL_INTERFACE;
        else
            call->u.call.invoke_kind = AST_CALL_VIRTUAL;
    }
    AstTypeRef nt = tmp.return_type;
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "RETYPE owner=%s name=%s esig=%s nt.kind=%d nt.sig=%s\n",
                owner, name, esig, (int)nt.kind, nt.sig ? nt.sig : "-");
    free(tmp.params);
    free(tmp.throws_names);
    free(hit.desc);
    free(hit.signature);
    free(hit.decl_owner);
    if (nt.kind == AST_TY_VOID) return 0;
    *out = nt;
    return 1;
}

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

/* P2.4 target typing: 判断调用返回签名是否只依赖“可由目标类型推断”的方法类型变量。
   保守边界：只要某个返回类型变量同时出现在形参签名中，就仍由实参推断，不在返回/赋值
   上下文做整体覆盖；空参工厂方法（Collections.emptyList、Optional.empty 等）是主路径。 */
static int sig_range_has_var(const char *start, const char *end,
                            const char *name) {
    if (!start || !end || end < start || !name || !*name) return 0;
    size_t n = strlen(name);
    for (const char *p = start; p + n + 2 <= end; p++) {
        if (p[0] == 'T' && strncmp(p + 1, name, n) == 0 && p[n + 1] == ';')
            return 1;
    }
    return 0;
}

static int call_return_target_poly(Sema *S, const AstExpr *e) {
    if (!S || !e || e->kind != AST_EX_CALL) return 0;
    const char *name = e->u.call.name;
    const char *desc = e->u.call.desc;
    const char *owner = e->u.call.decl_owner ? e->u.call.decl_owner
                                            : e->u.call.owner;
    if (!name || !desc) return 0;
    if (!owner && S->cls) owner = S->cls->name;
    if (!owner) return 0;

    const char *msig = NULL;
    char *local_sig = NULL;
    const ClassFile *cf = NULL;

    int ci = class_index(S, owner);
    if (ci >= 0) {
        int seen[64], sn = 0;
        while (ci >= 0 && msig == NULL) {
            int dup = 0;
            for (int k = 0; k < sn; k++) if (seen[k] == ci) dup = 1;
            if (dup) break;
            if (sn < 64) seen[sn++] = ci;
            AstClass *cl = (AstClass *)S->classes[ci].decl;
            for (int i = 0; i < cl->method_count; i++) {
                AstMethod *m = &cl->methods[i];
                if (!m->generic_sig || strcmp(m->name, name) != 0) continue;
                char *md = build_ast_descriptor(S, m);
                int same = md && strcmp(md, desc) == 0;
                free(md);
                if (same) {
                    local_sig = dup_text(m->generic_sig);
                    msig = local_sig;
                    break;
                }
            }
            if (msig) break;
            ci = S->classes[ci].super;
        }
    } else {
        cf = symtab_external_cf(owner, S->classpath);
        if (cf) {
            const MethodInfo *mi = cf->find_method(cf, name, desc);
            if (mi && mi->signature_index)
                msig = cf_utf8(cf, mi->signature_index);
        }
    }

    int result = 0;
    if (msig && *msig == '<') {
        ExtTypeMap formals;
        memset(&formals, 0, sizeof(formals));
        generic_sig_collect_formals(msig, &formals);
        const char *p = generic_sig_skip_formals(msig);
        if (formals.count > 0 && *p == '(') {
            const char *params_start = p + 1;
            p++;
            while (*p && *p != ')') p = generic_sig_skip_type(p);
            if (*p == ')') {
                const char *params_end = p;
                const char *ret_start = p + 1;
                const char *ret_end = generic_sig_skip_type(ret_start);
                int return_dep = 0;
                int arg_bound_dep = 0;
                for (int i = 0; i < formals.count; i++) {
                    const char *vn = formals.items[i].name;
                    if (sig_range_has_var(ret_start, ret_end, vn)) {
                        return_dep = 1;
                        if (sig_range_has_var(params_start, params_end, vn))
                            arg_bound_dep = 1;
                    }
                }
                /* 1=仅返回侧依赖，可安全按目标类型推断/插 checkcast；
                   2=返回变量也出现在形参中；同擦除集合工厂链允许未检查目标细化。 */
                if (return_dep) result = arg_bound_dep ? 2 : 1;
            }
        }
    }

    free(local_sig);
    /* cf 为 Symtab 缓存借用，无需释放 */
    return result;
}

/* 在 return / 局部变量声明 / 赋值上下文里，为无实参约束的泛型工厂调用补目标类型。
   泛型擦除相同（List<T> -> List<Origin>）只细化语义类型；返回类型变量擦除为 Object
   等不同原始类型时补 checkcast，保证字节码通过 JVM 校验。 */
/* 目标类型细化核心：需要目标类型的调用工厂 / 钻石构造器在拿到目标类型后，
   擦除相同则只细化语义类型；原始类型不同但可向下转型则补 checkcast。 */
static AstTypeRef refine_target_type(Sema *S, AstExpr **ep, AstTypeRef got,
                                     AstTypeRef want) {
    /* String 的内置类型 kind 也参与目标类型细化（如 <T> T getAttribute()
       赋值给 String）。 */
    if (want.kind == AST_TY_STRING && (!want.cls || !want.cls[0])) {
        want.kind = AST_TY_OBJECT;
        want.cls = "java/lang/String";
    }
    if (!ep || !*ep || S->failed || want.kind != AST_TY_OBJECT ||
        !want.cls || got.kind != AST_TY_OBJECT || !got.cls)
        return got;
    if (ty_assignable(S, want, got)) return got;

    AstExpr *e = *ep;

    AstTypeRef raw_want = ast_ty_object(want.cls);
    AstTypeRef raw_got = ast_ty_object(got.cls);
    int same_raw = !strcmp(got.cls, want.cls);
    int up_assignable = ty_assignable(S, raw_want, raw_got);
    int down_castable = ty_assignable(S, raw_got, raw_want);
    int poly_kind = (e->kind == AST_EX_CALL)
                        ? call_return_target_poly(S, e)
                        : 0;
    int target_poly = poly_kind == 1 ||
                      (same_raw && poly_kind == 2) ||
                      (poly_kind == 2 && got.kind == AST_TY_OBJECT &&
                       got.cls && strcmp(got.cls, "java/lang/Object") == 0);
    int diamond_ctor = (e->kind == AST_EX_NEW_OBJECT &&
                        e->u.new_object.type_args &&
                        e->u.new_object.type_args[0] == '\0');
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "REFINE kind=%d got=%s want=%s pk=%d same=%d up=%d down=%d gsig=%s wsig=%s\n",
                (int)e->kind, got.cls ? got.cls : "-", want.cls ? want.cls : "-",
                poly_kind, same_raw, up_assignable, down_castable,
                got.sig ? got.sig : "(null)", want.sig ? want.sig : "(null)");
    if (!same_raw && !up_assignable && !down_castable) return got;

    if (!target_poly && !diamond_ctor) return got;

    if (!same_raw && !up_assignable && down_castable) {
        if (synthesize_reference_cast(S, ep, want) != 0) return got;
    } else {
        e->ty = want;
    }
    return want;
}

static AstTypeRef type_of_target_call(Sema *S, AstExpr **ep,
                                      AstTypeRef want) {
    AstTypeRef got = type_of_expected(S, *ep, want);
    return refine_target_type(S, ep, got, want);
}

/* 调用实参位置的目标类型传播：实参已经按无限定上下文求过类型，但泛型工厂调用
   （Collections.emptyList()）与钻石构造器（new ArrayList<>()）的最终类型由
   形参决定。这里用选定方法的形参类型再做一次语义类型细化。 */
static int retarget_call_args(Sema *S, AstExpr **args, int arg_count,
                              const AstMethod *callee) {
    if (!callee || (callee->param_count < 1 && arg_count > 0)) return 0;
    int va = callee->is_varargs && callee->param_count >= 1;
    int fixed = va ? callee->param_count - 1 : callee->param_count;
    AstTypeRef va_elem = va ? ast_ty_element(callee->params[fixed].type)
                            : ast_ty_builtin(AST_TY_VOID);
    for (int i = 0; i < arg_count; i++) {
        AstExpr *a = args[i];
        if (!a || is_poly_expr(a) || is_deferred_cond_arg(a)) continue;
        int targetable = 0;
        if (getenv("CSGC_DEBUG_INFER") && a && a->kind == AST_EX_CALL)
            fprintf(stderr, "RETARGET-ARG name=%s desc=%s inv=%d callee=%s p%d=%s\n",
                    a->u.call.name ? a->u.call.name : "-",
                    a->u.call.desc ? "yes" : "no", (int)a->u.call.invoke_kind,
                    callee && callee->name ? callee->name : "-", i,
                    i < fixed && callee && callee->params ? (callee->params[i].type.sig ? callee->params[i].type.sig : (callee->params[i].type.cls ? callee->params[i].type.cls : "-")) : "-");
        if (a->kind == AST_EX_CALL && !a->u.call.desc)
            targetable = 1;
        else if (a->kind == AST_EX_CALL && a->u.call.desc && a->u.call.invoke_kind == 0)
            targetable = 1;
        else if (a->kind == AST_EX_CALL && call_return_target_poly(S, a) != 0)
            targetable = 1;
        else if (a->kind == AST_EX_NEW_OBJECT && a->u.new_object.type_args &&
                 a->u.new_object.type_args[0] == '\0')
            targetable = 1;
        if (!targetable) continue;
        AstTypeRef want;
        if (i < fixed) {
            want = callee->params[i].type;
        } else if (va) {
            if (i == fixed && arg_count == callee->param_count)
                want = callee->params[fixed].type; /* 数组整体传入 */
            else
                want = va_elem;
        } else {
            continue;
        }
        if (want.kind == AST_TY_VOID) continue;
        if (a->kind == AST_EX_CALL && (!a->u.call.desc || a->u.call.invoke_kind == 0)) {
            AstTypeRef nt = type_of_expected(S, a, want);
            if (S->failed) return -1;
            if (nt.kind != AST_TY_VOID) a->ty = nt;
            continue;
        }
        refine_target_type(S, &args[i], args[i]->ty, want);
        if (S->failed) return -1;
    }
    return 0;
}

/* P2.4：本单元泛型类/泛型方法的调用点替换。
   用 Receiver 的 Signature 映射类类型变量，用实参类型推断方法自身类型变量，
   只改临时 AstMethod（用于参数检查与表达式类型），擦除描述符仍取原声明。 */
static void local_build_owner_map(Sema *S, const AstClass *owner,
                                  const char *recv_sig,
                                  const char *owner_args_text,
                                  const AstClass *subcl, ExtTypeMap *map) {
    memset(map, 0, sizeof(*map));
    if (!owner) return;
    SemTypeVar ivars[64];
    int in = sema_collect_class_vars(S, owner, ivars, 64);
    for (int i = 0; i < in; i++)
        ext_map_put(S, map, ivars[i].name,
                    ast_ty_object(ivars[i].erasure), 1);
    if (in <= 0) return;
    /* 类体内部通过 this 读取本类字段时没有单独的接收者签名。
       此时 T 仍是本类类型变量，不能擦成 Object。例如 RetOps.peek
       返回字段 original（类型 R<T>）。 */
    if ((!recv_sig || !recv_sig[0]) &&
        (!owner_args_text || !owner_args_text[0]) &&
        owner->name && S->cls && S->cls->name &&
        (strcmp(owner->name, S->cls->name) == 0 ||
         (subcl && subcl->name && strcmp(owner->name, subcl->name) == 0))) {
        for (int i = 0; i < in; i++) {
            AstTypeRef self = ast_ty_object(
                sema_intern(S, ivars[i].erasure && ivars[i].erasure[0]
                                   ? ivars[i].erasure
                                   : "java/lang/Object"));
            char sbuf[96];
            size_t nl = strlen(ivars[i].name);
            if (nl + 3 <= sizeof(sbuf)) {
                sbuf[0] = 'T';
                memcpy(sbuf + 1, ivars[i].name, nl);
                sbuf[nl + 1] = ';';
                sbuf[nl + 2] = 0;
                self.sig = sema_intern(S, sbuf);
            }
            map->items[i].type = self;
            map->items[i].resolved = 1;
        }
        return;
    }
    if (recv_sig && recv_sig[0]) {
        char raw[256];
        const char *a = NULL, *ae = NULL;
        if (generic_sig_class_parts(recv_sig, raw, sizeof(raw), &a, &ae, NULL) &&
            a && ae) {
            /* 接收者类型实参里的调用方类型变量（如 <S> S f(Box<S> b) 的 S）
               需保留为类型变量签名，不能当成未知 Object。 */
            ExtTypeMap caller_map;
            infer_local_erasure_map(S, &caller_map);
            const char *p = a;
            for (int i = 0; i < in && p < ae; i++) {
                const char *next = generic_arg_skip(p);
                if (!next || next <= p) break;
                char wild = 0;
                const char *sp = p;
                if (*sp == '*') { wild = '*'; sp++; }
                else if (*sp == '+' || *sp == '-') wild = *sp++;
                char seg[512];
                size_t len = (sp < next) ? (size_t)(next - sp) : 0;
                if (len >= sizeof(seg)) len = sizeof(seg) - 1;
                memcpy(seg, sp, len);
                seg[len] = 0;
                AstTypeRef at;
                if (wild == '*') {
                    /* ? 的捕获上界取对应形参的擦除上界（JLS 4.5.1）：
                       E extends State 的 Ev<?> 捕获为 State，而不是 Object。 */
                    const char *bound = (i < in && ivars[i].erasure)
                                            ? ivars[i].erasure
                                            : "java/lang/Object";
                    at = ast_ty_object(sema_intern(S, bound));
                    map->items[i].type = at;
                    map->items[i].resolved = 1;
                    map->items[i].wildcard = '*';
                } else if (generic_sig_parse_type(S, seg, &caller_map, NULL,
                                                  &at, NULL)) {
                    map->items[i].type = at;
                    if (map->items[i].type.cls)
                        map->items[i].type.cls =
                            sema_intern(S, map->items[i].type.cls);
                    map->items[i].resolved = 1;
                    if (wild) map->items[i].wildcard = wild;
                }
                p = next;
            }
        }
        return;
    }
    if (owner_args_text && owner_args_text[0]) {
        SemTypeVar cvars[64];
        int cn = subcl ? sema_collect_class_vars(S, subcl, cvars, 64) : 0;
        AstTypeRef actuals[32];
        memset(actuals, 0, sizeof(actuals));
        int an = sema_parse_src_arg_types(S, owner_args_text, cvars, cn,
                                          actuals, 32);
        for (int i = 0; i < in && i < an; i++) {
            map->items[i].type = actuals[i];
            map->items[i].resolved = 1;
        }
    }
}

static AstTypeRef local_subst_decl_type(Sema *S, const AstTypeRef *ty,
                                        const AstClass *owner,
                                        const AstClass *subcl,
                                        const char *recv_sig,
                                        const char *owner_args_text) {
    if (!ty || !ty->sig || !ty->sig[0] || !owner || !owner->type_params)
        return ty ? *ty : ast_ty_builtin(AST_TY_VOID);
    ExtTypeMap map;
    local_build_owner_map(S, owner, recv_sig, owner_args_text, subcl, &map);
    AstTypeRef out;
    if (generic_sig_parse_type(S, ty->sig, &map, NULL, &out, NULL))
        return out;
    return *ty;
}

/* ---------- 本地泛型方法实参推断（嵌套类型变量匹配） ----------
   把形参签名（如 Ljava/util/List<TT;>;）与实参签名（如
   Ljava/util/ArrayList<Ljava/lang/String;>;）递归匹配，经父类/接口视图
   抽取各层类型实参，给方法自身类型变量绑定实际类型。 */
/* 把调用方的类型变量表示为「擦除类 + 保留 TT; 签名」：方法实参推断遇到调用方
   类型变量（如 <T> f(Class<T>) 内转发 f(type)）时应绑定到该变量本身而非其
   Object 擦除，否则嵌套泛型实参会因不变性失配。 */
static AstTypeRef infer_var_ref(Sema *S, const char *name,
                                const char *erasure) {
    AstTypeRef t = ast_ty_object(
        sema_intern(S, erasure && erasure[0] ? erasure : "java/lang/Object"));
    char sbuf[96];
    snprintf(sbuf, sizeof(sbuf), "T%.80s;", name);
    t.sig = sema_intern(S, sbuf);
    return t;
}

static void infer_local_erasure_map(Sema *S, ExtTypeMap *out) {
    memset(out, 0, sizeof(*out));
    SemTypeVar vars[64];
    int vn = 0;
    if (S->cls)
        vn = sema_collect_class_vars(S, S->cls, vars, 64);
    for (int i = 0; i < vn; i++)
        ext_map_put(S, out, vars[i].name,
                    infer_var_ref(S, vars[i].name, vars[i].erasure), 1);
    if (S->method && S->method->type_params) {
        SemTypeVar mvars[64];
        int mn = sema_parse_type_vars(S, S->method->type_params, mvars, 64);
        for (int i = 0; i < mn; i++) {
            if (!ext_map_find(out, mvars[i].name))
                ext_map_put(S, out, mvars[i].name,
                            infer_var_ref(S, mvars[i].name, mvars[i].erasure), 1);
        }
    }
}

static const char *infer_sig_type_end(const char *p, const char *end) {
    if (!p || p >= end) return p;
    if (*p == '+' || *p == '-') {
        p++;
        if (p >= end) return p;
    }
    if (*p == '*') return p + 1;
    while (p < end && *p == '[') p++;
    if (p >= end) return p;
    if (*p == 'T') {
        while (p < end && *p != ';') p++;
        return p < end ? p + 1 : p;
    }
    if (*p == 'L') {
        int angle = 0;
        p++;
        while (p < end) {
            if (*p == '<') angle++;
            else if (*p == '>') angle--;
            else if (*p == ';' && angle == 0) return p + 1;
            p++;
        }
        return p;
    }
    return p + 1;
}

static int infer_split_class(const char *p, const char *end,
                             char *raw, size_t rawcap,
                             const char **ab, const char **ae) {
    if (!p || p >= end || *p != 'L') return 0;
    const char *q = p + 1;
    while (q < end && *q != '<' && *q != ';') q++;
    size_t n = (size_t)(q - p - 1);
    if (n >= rawcap) n = rawcap - 1;
    memcpy(raw, p + 1, n);
    raw[n] = 0;
    *ab = *ae = NULL;
    if (q < end && *q == '<') {
        int depth = 1;
        const char *a = q + 1;
        q++;
        while (q < end && depth > 0) {
            if (*q == '<') depth++;
            else if (*q == '>') depth--;
            if (depth == 0) break;
            q++;
        }
        if (depth != 0) return 0;
        *ab = a;
        *ae = q;
    }
    return 1;
}

/* 计算 src 视图（如 ArrayList<String>）映射到 target 父类/接口后的参数化签名。 */
static int infer_src_view_sig(Sema *S, const char *src_owner,
                              const char *src_sig, const char *target,
                              char *out, size_t cap) {
    if (!S || !src_owner || !target || !out || cap == 0) return 0;
    if (strcmp(src_owner, target) == 0) {
        if (src_sig && src_sig[0]) snprintf(out, cap, "%s", src_sig);
        else snprintf(out, cap, "L%s;", target);
        return 1;
    }
    char full[1024];
    if (src_sig && src_sig[0]) snprintf(full, sizeof(full), "%s", src_sig);
    else snprintf(full, sizeof(full), "L%s;", src_owner);
    ExtTypeMap mapped;
    memset(&mapped, 0, sizeof(mapped));
    if (!ext_generic_decl_map_with_sig(S, src_owner, full, target, &mapped)) {
        if (class_name_is_sub(S, src_owner, target)) {
            snprintf(out, cap, "L%s;", target);
            return 1;
        }
        return 0;
    }
    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    int fn = ext_generic_formal_names(S, target, &formals);
    int n = snprintf(out, cap, "L%s", target);
    if (n < 0 || (size_t)n + 2 >= cap) return 0;
    size_t pos = (size_t)n;
    if (fn <= 0) {
        out[pos++] = ';';
        out[pos] = 0;
        return 1;
    }
    out[pos++] = '<';
    out[pos] = 0;
    for (int i = 0; i < fn; i++) {
        const ExtTypeVar *v = ext_map_find(&mapped, formals.items[i].name);
        char vbuf[1100];
        vbuf[0] = 0;
        if (!v || v->resolved != 1 ||
            (v->wildcard != '*' && !v->type.sig && !v->type.cls)) {
            snprintf(vbuf, sizeof(vbuf), "*");
        } else if (v->wildcard == '*') {
            snprintf(vbuf, sizeof(vbuf), "*");
        } else {
            char tbuf[1024];
            const char *ts = NULL;
            if (v->type.sig && v->type.sig[0]) ts = v->type.sig;
            else if (build_type_sig(S, &v->type, NULL, 0, tbuf, sizeof(tbuf)) &&
                     tbuf[0])
                ts = tbuf;
            if (!ts) ts = "Ljava/lang/Object;";
            if (v->wildcard == '+' || v->wildcard == '-')
                snprintf(vbuf, sizeof(vbuf), "%c%s", v->wildcard, ts);
            else
                snprintf(vbuf, sizeof(vbuf), "%s", ts);
        }
        size_t vl = strlen(vbuf);
        if (pos + vl + 2 >= cap) return 0;
        memcpy(out + pos, vbuf, vl);
        pos += vl;
        out[pos] = 0;
    }
    if (pos + 2 >= cap) return 0;
    out[pos++] = '>';
    out[pos++] = ';';
    out[pos] = 0;
    return 1;
}

static int infer_parse_seg(Sema *S, const char *s, const char *se,
                           const ExtTypeMap *caller_map, AstTypeRef *out) {
    if (!s || s >= se) return 0;
    if (*s == '+' || *s == '-') {
        s++;
        if (s >= se) return 0;
    }
    if (*s == '*') return 0;
    char buf[512];
    size_t n = (size_t)(se - s);
    if (n >= sizeof(buf)) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    const char *nxt = NULL;
    if (!generic_sig_parse_type(S, buf, caller_map, NULL, out, &nxt)) return 0;
    /* 原始类型实参（如 Filter.class 的 Class<Filter>）：不要按捕获转成
       Filter<*>。原始类型应保持 raw，否则回调方法签名变成 Filter<*> 后
       与 Filter<X> 不变失配（LambdaSafe.callback(Filter.class, filter, e)）。 */
    if (buf[0] == 'L' && !strchr(buf, '<') && out->sig &&
        strchr(out->sig, '<')) {
        out->sig = sema_intern(S, buf);
    }
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[PARSE_SEG] seg='%s' -> k=%d cls=%s sig=%s next=%s\n",
                buf, (int)out->kind, out->cls ? out->cls : "-",
                out->sig ? out->sig : "-", nxt ? nxt : "(null)");
    return nxt && *nxt == 0;
}

/* 已有绑定与新约束合并：子类型约束取较宽的超类型（JLS 推断的 lub 简化），
   互不相关的类型记为冲突（resolved=2，按擦除处理）。 */
static void infer_join_bound(Sema *S, ExtTypeVar *mv, AstTypeRef at) {
    if (!S || !mv || mv->resolved != 1) return;
    if (at.kind == mv->type.kind &&
        ((!at.cls && !mv->type.cls) ||
         (at.cls && mv->type.cls && strcmp(at.cls, mv->type.cls) == 0))) {
        int sigs_same = ((!at.sig && !mv->type.sig) ||
                         (at.sig && mv->type.sig && strcmp(at.sig, mv->type.sig) == 0));
        if (sigs_same) return;
        /* 原始类型约束（raw，无类型实参）与同一泛型类的参数化约束合并时，
           保留参数化类型；否则 Class<Filter> 会把 C 拉成 Filter<*> 再与
           回调实参 Filter<X> 不变失配。 */
        if (mv->type.sig && !strchr(mv->type.sig, '<') &&
            at.sig && strchr(at.sig, '<')) {
            mv->type = at;
            if (mv->type.cls) mv->type.cls = sema_intern(S, mv->type.cls);
            return;
        }
        if (at.sig && !strchr(at.sig, '<') &&
            mv->type.sig && strchr(mv->type.sig, '<'))
            return;
        /* 同一泛型类、不同实参类型（Class<Object> 与 Class<Class>）：
           公共上界取带通配符的同一泛型类 Class<?>。 */
        if (mv->type.kind == AST_TY_OBJECT && mv->type.cls) {
            const char *sig = mv->type.sig;
            char buf[512];
            size_t base_len = 0;
            int nargs = 1;
            if (sig && sig[0] == 'L') {
                const char *lt = strchr(sig, '<');
                if (lt) {
                    base_len = (size_t)(lt - sig);
                    int depth = 0;
                    for (const char *q = lt + 1; *q && *q != ';'; q++) {
                        if (*q == '<') depth++;
                        else if (*q == '>') { if (depth == 0) break; depth--; }
                        else if (*q == ',' && depth == 0) nargs++;
                    }
                } else {
                    base_len = strlen(sig) - 1; /* 去掉 ';' */
                }
            }
            if (base_len > 0 && base_len < sizeof(buf) - 16) {
                memcpy(buf, sig, base_len);
                buf[base_len] = 0;
                size_t pos = base_len;
                if (sig && strchr(sig, '<')) {
                    buf[pos++] = '<';
                    for (int k = 0; k < nargs; k++) buf[pos++] = '*';
                    buf[pos++] = '>';
                }
                buf[pos++] = ';';
                buf[pos] = 0;
                mv->type.sig = sema_intern(S, buf);
            }
        }
        return;
    }
    if (ty_assignable(S, mv->type, at)) return;
    if (ty_assignable(S, at, mv->type)) {
        mv->type = at;
        if (mv->type.cls) mv->type.cls = sema_intern(S, mv->type.cls);
        return;
    }
    mv->resolved = 2;
}

static void infer_bind_var(Sema *S, ExtTypeMap *method_map, const char *var,
                           AstTypeRef at, const ExtTypeMap *class_map,
                           char wildcard) {
    if (!S || !method_map || !var || !var[0]) return;
    if (class_map && ext_map_find(class_map, var)) return;
    if (!is_ref_type(at)) at = boxed_type_ref(at);
    if (!is_ref_type(at) || (at.kind == AST_TY_OBJECT && !at.cls)) return;
    ExtTypeVar *mv = NULL;
    for (int i = 0; i < method_map->count; i++) {
        if (strcmp(method_map->items[i].name, var) == 0) {
            mv = &method_map->items[i];
            break;
        }
    }
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[BIND] var=%s at(k=%d cls=%s sig=%s) wild=%c\n", var,
                (int)at.kind, at.cls ? at.cls : "-", at.sig ? at.sig : "-",
                wildcard ? wildcard : '0');
    if (!mv) {
        ext_map_put(S, method_map, var, at, 1);
        for (int i = 0; i < method_map->count; i++) {
            if (strcmp(method_map->items[i].name, var) == 0) {
                mv = &method_map->items[i];
                break;
            }
        }
    }
    if (!mv) return;
    if (mv->resolved == 0) {
        mv->type = at;
        if (mv->type.cls) mv->type.cls = sema_intern(S, mv->type.cls);
        mv->resolved = 1;
    } else if (mv->resolved == 1) {
        infer_join_bound(S, mv, at);
    }
    if (wildcard && mv->wildcard == 0) mv->wildcard = wildcard;
}

static int infer_match_seg(Sema *S, const char *p, const char *pe,
                           const char *s, const char *se,
                           const ExtTypeMap *class_map, ExtTypeMap *method_map,
                           const ExtTypeMap *caller_map, int depth);
static int infer_match_args(Sema *S, const char *p, const char *pe,
                            const char *s, const char *se,
                            const ExtTypeMap *class_map, ExtTypeMap *method_map,
                            const ExtTypeMap *caller_map, int depth);

static int infer_match_args(Sema *S, const char *p, const char *pe,
                            const char *s, const char *se,
                            const ExtTypeMap *class_map, ExtTypeMap *method_map,
                            const ExtTypeMap *caller_map, int depth) {
    const char *pp = p, *ss = s;
    while (pp && pp < pe) {
        while (pp < pe && *pp == ',') pp++;
        if (pp >= pe) break;
        while (ss < se && *ss == ',') ss++;
        if (ss >= se) return 0;
        const char *pn = infer_sig_type_end(pp, pe);
        const char *sn = infer_sig_type_end(ss, se);
        if (pn <= pp || sn <= ss) return 0;
        if (*pp != '*') {
            if (!infer_match_seg(S, pp, pn, ss, sn, class_map, method_map,
                                 caller_map, depth + 1))
                return 0;
        }
        pp = pn;
        ss = sn;
    }
    return 1;
}

static int infer_match_seg(Sema *S, const char *p, const char *pe,
                           const char *s, const char *se,
                           const ExtTypeMap *class_map, ExtTypeMap *method_map,
                           const ExtTypeMap *caller_map, int depth) {
    if (!p || !s || p >= pe || s >= se || depth > 24) return 0;
    if (*p == '+' || *p == '-') {
        p++;
        if (p >= pe) return 0;
    }
    char src_wild = 0;
    if (*s == '+' || *s == '-') {
        src_wild = *s;
        s++;
        if (s >= se) return 0;
    }
    if (*s == '*') {
        if (*p == 'T') {
            char var[64];
            int k = 0;
            const char *q = p + 1;
            while (q < pe && *q != ';' && k < (int)sizeof(var) - 1)
                var[k++] = *q++;
            var[k] = 0;
            if (k > 0) {
                AstTypeRef obj = ast_ty_object("java/lang/Object");
                infer_bind_var(S, method_map, var, obj, class_map, '*');
            }
        }
        return 1;
    }
    if (*p == 'T') {
        char var[64];
        int k = 0;
        const char *q = p + 1;
        while (q < pe && *q != ';' && k < (int)sizeof(var) - 1) var[k++] = *q++;
        var[k] = 0;
        if (k == 0) return 0;
        AstTypeRef at;
        if (infer_parse_seg(S, s, se, caller_map, &at))
            infer_bind_var(S, method_map, var, at, class_map, src_wild);
        return 1;
    }
    if (*p == '[') {
        if (*s != '[') return 0;
        return infer_match_seg(S, p + 1, pe, s + 1, se, class_map, method_map,
                               caller_map, depth + 1);
    }
    if (*p == 'L') {
        char praw[256], sraw[256];
        const char *pab = NULL, *pae = NULL, *sab = NULL, *sae = NULL;
        if (!infer_split_class(p, pe, praw, sizeof(praw), &pab, &pae)) return 1;
        if (!pab || !pae || pab >= pae) return 1; /* 形参无类型实参：无需推断 */
        if (*s != 'L') return 0;
        if (!infer_split_class(s, se, sraw, sizeof(sraw), &sab, &sae)) return 0;
        const char *ab = NULL, *ae = NULL;
        if (strcmp(praw, sraw) == 0) {
            ab = sab;
            ae = sae;
        } else {
            char sfull[1024];
            size_t sl = (size_t)(se - s);
            if (sl >= sizeof(sfull)) return 0;
            memcpy(sfull, s, sl);
            sfull[sl] = 0;
            char view[2048];
            if (!infer_src_view_sig(S, sraw, sfull, praw, view, sizeof(view)))
                return 0;
            const char *vend = view + strlen(view);
            char vraw[256];
            const char *vab = NULL, *vae = NULL;
            if (!infer_split_class(view, vend, vraw, sizeof(vraw), &vab, &vae))
                return 0;
            if (strcmp(vraw, praw) != 0) return 0;
            ab = vab;
            ae = vae;
        }
        if (!ab || !ae || ab >= ae) return 0;
        return infer_match_args(S, pab, pae, ab, ae, class_map, method_map,
                                caller_map, depth + 1);
    }
    return 1;
}

/* 计算接收者类型（recv_cls + recv_sig）视角下某声明类 target 的参数化签名视图，
   供 local_generic_apply_method / local_generic_infer_poly_returns 的 view_sig 使用。
   需涵盖本地类继承本地类、本地类继承外部类等跨继承层级的类型实参映射。 */
static const char *local_receiver_view_sig(Sema *S, const char *recv_cls,
                                           const char *recv_sig,
                                           const char *target,
                                           char *buf, size_t cap) {
    if (!recv_cls || !recv_cls[0] || !target || !target[0] || !buf || cap == 0)
        return recv_sig;
    if (infer_src_view_sig(S, recv_cls, recv_sig, target, buf, cap))
        return buf;
    return recv_sig;
}

/* 当前类的自视图签名 `Lpkg/Cls<TT;...>;`（无类型参数返回 NULL）。 */
static const char *local_self_view_sig(Sema *S, char *buf, size_t cap) {
    if (!S || !S->cls || !S->cls->name || !buf || cap == 0) return NULL;
    SemTypeVar vars[64];
    int n = sema_parse_type_vars(S, S->cls->type_params, vars, 64);
    if (n <= 0) return NULL;
    size_t used = 0;
    int w = snprintf(buf, cap, "L%s<", S->cls->name);
    if (w < 0 || (size_t)w >= cap) return NULL;
    used = (size_t)w;
    for (int i = 0; i < n; i++) {
        w = snprintf(buf + used, cap - used, "T%s;", vars[i].name);
        if (w < 0 || used + (size_t)w >= cap) return NULL;
        used += (size_t)w;
    }
    w = snprintf(buf + used, cap - used, ">;");
    if (w < 0 || used + (size_t)w >= cap) return NULL;
    return buf;
}

static int local_generic_apply_method(Sema *S, const AstClass *cl,
                                      const char *view_sig,
                                      AstExpr **args, int argc,
                                      const AstMethod *decl,
                                      AstMethod *out,
                                      const ExtTypeMap *forced) {
    if (!decl || !out || !decl->generic_sig) return 0;
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[LG-ENTER] name=%s gs=%s pc=%d argc=%d view=%s\n",
                decl->name ? decl->name : "-", decl->generic_sig,
                decl->param_count, argc, view_sig ? view_sig : "-");
    *out = *decl;
    if (decl->param_count > 0) {
        out->params = calloc((size_t)decl->param_count, sizeof(AstParam));
        if (!out->params) return -1;
        memcpy(out->params, decl->params,
               (size_t)decl->param_count * sizeof(AstParam));
    } else {
        out->params = NULL;
    }
    ExtTypeMap class_map;
    memset(&class_map, 0, sizeof(class_map));
    SemTypeVar cvars[64];
    int cn = cl ? sema_collect_class_vars(S, cl, cvars, 64) : 0;
    for (int i = 0; i < cn; i++)
        ext_map_put(S, &class_map, cvars[i].name,
                    ast_ty_object(cvars[i].erasure), 1);
    if (view_sig && view_sig[0] && cn > 0) {
        char raw[256];
        const char *a = NULL, *ae = NULL;
        if (generic_sig_class_parts(view_sig, raw, sizeof(raw), &a, &ae, NULL) &&
            a && ae) {
            ExtTypeMap caller_map;
            infer_local_erasure_map(S, &caller_map);
            const char *p = a;
            for (int i = 0; i < cn && p < ae; i++) {
                const char *next = generic_arg_skip(p);
                if (!next || next <= p) break;
                char wild = 0;
                const char *sp = p;
                if (*sp == '*') { wild = '*'; sp++; }
                else if (*sp == '+' || *sp == '-') wild = *sp++;
                char seg[512];
                size_t len = (sp < next) ? (size_t)(next - sp) : 0;
                if (len >= sizeof(seg)) len = sizeof(seg) - 1;
                memcpy(seg, sp, len);
                seg[len] = 0;
                AstTypeRef at;
                if (wild == '*') {
                    const char *bound = (i < cn && cvars[i].erasure)
                                            ? cvars[i].erasure
                                            : "java/lang/Object";
                    at = ast_ty_object(sema_intern(S, bound));
                    class_map.items[i].type = at;
                    class_map.items[i].resolved = 1;
                    class_map.items[i].wildcard = '*';
                } else if (generic_sig_parse_type(S, seg, &caller_map, NULL,
                                                  &at, NULL)) {
                    class_map.items[i].type = at;
                    if (class_map.items[i].type.cls)
                        class_map.items[i].type.cls =
                            sema_intern(S, class_map.items[i].type.cls);
                    class_map.items[i].resolved = 1;
                    if (wild) class_map.items[i].wildcard = wild;
                }
                p = next;
            }
        }
    }

    ExtTypeMap method_map;
    memset(&method_map, 0, sizeof(method_map));
    if (getenv("CSGC_DEBUG_INFER")) {
        fprintf(stderr, "[LG-CLASSMAP]");
        for (int ci2 = 0; ci2 < class_map.count; ci2++)
            fprintf(stderr, " %s(r%d %s)", class_map.items[ci2].name,
                    class_map.items[ci2].resolved,
                    class_map.items[ci2].type.sig ? class_map.items[ci2].type.sig : "-");
        fprintf(stderr, "\n");
    }
    generic_sig_collect_formals(decl->generic_sig, &method_map);
    for (int mi = 0; mi < method_map.count; mi++)
        ext_map_remove_name(&class_map, method_map.items[mi].name);
    if (forced) {
        for (int fi = 0; fi < forced->count; fi++) {
            const ExtTypeVar *in = &forced->items[fi];
            if (!in->resolved) continue;
            int slot = -1;
            for (int mi = 0; mi < method_map.count; mi++)
                if (strcmp(method_map.items[mi].name, in->name) == 0) {
                    slot = mi;
                    break;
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
    const char *p = generic_sig_skip_formals(decl->generic_sig);
    if (*p != '(') return 0;
    p++;
    const char *param_sig[32];
    int pn = 0;
    while (*p && *p != ')' && pn < 32) {
        param_sig[pn++] = p;
        p = generic_sig_skip_type(p);
    }
    if (*p != ')' || pn != decl->param_count) return 0;
    const char *params_end = p;
    p++;
    ExtTypeMap caller_map;
    infer_local_erasure_map(S, &caller_map);
    if (getenv("CSGC_DEBUG_INFER")) {
        fprintf(stderr, "[CALLERMAP] cls=%s n=%d", S->cls && S->cls->name ? S->cls->name : "-", caller_map.count);
        for (int ci2 = 0; ci2 < caller_map.count; ci2++)
            fprintf(stderr, " %s(res=%d sig=%s)", caller_map.items[ci2].name,
                    caller_map.items[ci2].resolved,
                    caller_map.items[ci2].type.sig ? caller_map.items[ci2].type.sig : "-");
        fprintf(stderr, "\n");
    }
    for (int i = 0; i < argc; i++) {
        int pi = i < pn ? i : pn - 1;
        if (pn <= 0) break;
        if (i >= pn && !decl->is_varargs) break;
        const char *pv = param_sig[pi];
        const char *pve = (pi + 1 < pn) ? param_sig[pi + 1] : params_end;
        int varargs_elem = 0;
        if (decl->is_varargs && pi == pn - 1) {
            if (*pv != '[') continue;
            int arg_is_array =
                argc == pn && args[i] &&
                ast_ty_element(args[i]->ty).kind != AST_TY_VOID;
            if (argc != pn || !arg_is_array) {
                pv++;
                varargs_elem = 1;
            }
        }
        (void)varargs_elem;
        AstExpr *arg = args[i];
        if (!arg || is_poly_expr(arg) || !arg->ty.kind) continue;
        if (arg->kind == AST_EX_NULL) continue;
        if (arg->ty.kind == AST_TY_VOID) continue;
        /* 返回类型只依赖目标类型的泛型工厂调用（如 Function.identity()）在
           拿到目标前是占位 Object 实参，不能反过来覆盖已有推断约束。 */
        if (arg->kind == AST_EX_CALL && call_return_target_poly(S, arg) == 1)
            continue;
        char abuf[1024];
        const char *asig = NULL;
        if (arg->ty.sig && arg->ty.sig[0]) {
            asig = arg->ty.sig;
        } else if (build_type_sig(S, &arg->ty, NULL, 0, abuf, sizeof(abuf)) &&
                   abuf[0]) {
            asig = abuf;
        }
        if (!asig || !asig[0]) continue;
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "[MATCH] pv='%.*s' asig='%s'\n", (int)(pve - pv), pv, asig);
        const char *ae = asig + strlen(asig);
        infer_match_seg(S, pv, pve, asig, ae, &class_map, &method_map,
                        &caller_map, 0);
    }
    /* 多态方法引用实参（如 getSorted(type, this::getDeclaredMethods, Method::getName)）
       无法通过 arg->ty 推断方法类型变量，改由 SAM 形参与实现方法签名反向撮合。 */
    for (int i = 0; i < argc && i < pn; i++) {
        if (!args[i] || args[i]->kind != AST_EX_METHOD_REF) continue;
        const char *pve = (i + 1 < pn) ? param_sig[i + 1] : params_end;
        infer_method_ref_arg(S, args[i], param_sig[i], pve, &class_map,
                             &method_map, &caller_map);
    }
    if (getenv("CSGC_DEBUG_INFER")) {
        for (int mi = 0; mi < method_map.count; mi++)
            fprintf(stderr, "[LG-LOCAL] %s res=%d wild=%c k=%d cls=%s sig=%s\n",
                    method_map.items[mi].name, method_map.items[mi].resolved,
                    method_map.items[mi].wildcard ? method_map.items[mi].wildcard : '0',
                    (int)method_map.items[mi].type.kind,
                    method_map.items[mi].type.cls ? method_map.items[mi].type.cls : "-",
                    method_map.items[mi].type.sig ? method_map.items[mi].type.sig : "-");
    }
    if (forced && method_map.count > 0) {
        for (int fi = 0; fi < forced->count; fi++) {
            for (int mi = 0; mi < method_map.count; mi++) {
                if (strcmp(method_map.items[mi].name,
                           forced->items[fi].name) == 0) {
                    method_map.items[mi].wildcard = 0;
                    break;
                }
            }
        }
    }
    for (int i = 0; i < pn && i < out->param_count; i++) {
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
            out->params[i].type = refined;
            if (getenv("CSGC_DEBUG_INFER"))
                fprintf(stderr, "[LG-PARAM] i=%d ps=%s refined=%s cls=%s kind=%d\n",
                        i, param_sig[i], refined.sig ? refined.sig : "-",
                        refined.cls ? refined.cls : "-", (int)refined.kind);
        }
    }
    AstTypeRef ret;
    if (generic_sig_parse_type(S, p, &class_map, &method_map, &ret, NULL))
        out->return_type = ret;
    /* throws 子句里的类型变量按推断结果/擦除替换（如 <T,X extends Throwable> ... throws X
       调用处由 lambda 返回推出 X=IllegalStateException 后不再视为受检异常）。 */
    if (decl->throws_count > 0) {
        char **tn = calloc((size_t)decl->throws_count, sizeof(char *));
        if (tn) {
            for (int i = 0; i < decl->throws_count; i++) {
                const char *orig = decl->throws_names ? decl->throws_names[i] : NULL;
                if (!orig) { tn[i] = NULL; continue; }
                const ExtTypeVar *mv = ext_map_find(&method_map, orig);
                if (!mv) mv = ext_map_find(&class_map, orig);
                if (mv && mv->resolved == 1 && mv->type.cls && mv->type.cls[0]) {
                    char vn[64];
                    /* 推断结果仍是类型变量（如 Ex 绑定到调用方的 Ex）时保留变量名，
                       不能只留下擦除上界 Exception。assertSuccess 调用
                       assertCode 并声明 throws Ex 即属此情况。 */
                    if (mv->type.sig &&
                        generic_sig_var_name(mv->type.sig, vn, sizeof(vn)))
                        tn[i] = (char *)sema_intern(S, vn);
                    else
                        tn[i] = (char *)sema_intern(S, mv->type.cls);
                } else
                    tn[i] = (char *)orig;
            }
            out->throws_names = tn;
        }
    }
    return 0;
}

/* 钻石构造器 `new Foo<>(args)`：类类型变量同样由实参推断，推断结果放进
   method_map（优先于 class_map 的擦除占位），再替换构造器形参。 */
static int local_generic_apply_ctor(Sema *S, const AstClass *cl,
                                    AstExpr **args, int argc,
                                    const AstMethod *decl,
                                    AstMethod *out) {
    if (!decl || !out || !decl->generic_sig) return 0;
    *out = *decl;
    if (decl->param_count > 0) {
        out->params = calloc((size_t)decl->param_count, sizeof(AstParam));
        if (!out->params) return -1;
        memcpy(out->params, decl->params,
               (size_t)decl->param_count * sizeof(AstParam));
    }
    ExtTypeMap class_map;
    memset(&class_map, 0, sizeof(class_map));
    SemTypeVar cvars[64];
    int cn = cl ? sema_collect_class_vars(S, cl, cvars, 64) : 0;
    for (int i = 0; i < cn; i++)
        ext_map_put(S, &class_map, cvars[i].name,
                    ast_ty_object(cvars[i].erasure), 1);
    ExtTypeMap method_map;
    memset(&method_map, 0, sizeof(method_map));
    generic_sig_collect_formals(decl->generic_sig, &method_map);
    const char *p = generic_sig_skip_formals(decl->generic_sig);
    if (*p != '(') return 0;
    p++;
    const char *param_sig[32];
    int pn = 0;
    while (*p && *p != ')' && pn < 32) {
        param_sig[pn++] = p;
        p = generic_sig_skip_type(p);
    }
    if (*p != ')' || pn != decl->param_count) return 0;
    const char *params_end = p;
    p++;
    ExtTypeMap caller_map;
    infer_local_erasure_map(S, &caller_map);
    for (int i = 0; i < argc; i++) {
        int pi = i < pn ? i : pn - 1;
        if (pn <= 0) break;
        if (i >= pn && !decl->is_varargs) break;
        const char *pv = param_sig[pi];
        const char *pve = (pi + 1 < pn) ? param_sig[pi + 1] : params_end;
        if (decl->is_varargs && pi == pn - 1) {
            if (*pv != '[') continue;
            int arg_is_array = argc == pn && args[i] &&
                               ast_ty_element(args[i]->ty).kind != AST_TY_VOID;
            if (argc != pn || !arg_is_array) pv++;
        }
        AstExpr *arg = args[i];
        if (!arg || is_poly_expr(arg) || !arg->ty.kind ||
            arg->ty.kind == AST_TY_VOID)
            continue;
        char abuf[1024];
        const char *asig = NULL;
        if (arg->ty.sig && arg->ty.sig[0])
            asig = arg->ty.sig;
        else if (build_type_sig(S, &arg->ty, NULL, 0, abuf, sizeof(abuf)) &&
                 abuf[0])
            asig = abuf;
        if (!asig || !asig[0]) continue;
        infer_match_seg(S, pv, pve, asig, asig + strlen(asig),
                        NULL, &method_map, &caller_map, 0);
    }
    for (int i = 0; i < pn && i < out->param_count; i++) {
        AstTypeRef refined;
        if (generic_sig_parse_type(S, param_sig[i], &class_map, &method_map,
                                   &refined, NULL))
            out->params[i].type = refined;
    }
    AstTypeRef ret;
    if (generic_sig_parse_type(S, p, &class_map, &method_map, &ret, NULL))
        out->return_type = ret;
    return 0;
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

/* 鏂规硶鑷湁鍙橀噺浣嶄簬鍑芥暟寮忓疄鍙傜殑宓屽杩斿洖浣嶇疆鏃讹紙渚嬪 <R> R m(Function<T,R>)锛夛紝
   棣栬疆鍙兘鎸変笂鐣?Object 妫€鏌?lambda锛沜heck_args_against 瀹屾垚鍚庣敤瀹為檯杩斿洖绫诲瀷
   鍙嶅悜缁戝畾 R锛屽苟閲嶈В鏋愬灞傛柟娉曡繑鍥炵鍚嶄笌 poly 瀹炲弬鐨勫疄渚嬫弿杩扮銆?*/
static void local_generic_infer_poly_returns(Sema *S, const AstClass *cl,
                                             const char *view_sig,
                                             AstExpr **args, int argc,
                                             const AstMethod *decl,
                                             AstMethod *m) {
    if (!S || !decl || !m || !decl->generic_sig || argc <= 0) return;
    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    const char *p = generic_sig_skip_formals(decl->generic_sig);
    generic_sig_collect_formals(decl->generic_sig, &formals);
    if (*p != '(') return;
    p++;
    const char *param_sig[32];
    int n = 0;
    while (*p && *p != ')' && n < 32) {
        param_sig[n++] = p;
        p = generic_sig_skip_type(p);
    }
    if (*p != ')' || n != m->param_count) return;

    ExtTypeMap class_map;
    memset(&class_map, 0, sizeof(class_map));
    if (cl) {
        SemTypeVar cvars[64];
        int cn = sema_collect_class_vars(S, cl, cvars, 64);
        for (int i = 0; i < cn; i++)
            ext_map_put(S, &class_map, cvars[i].name,
                        ast_ty_object(cvars[i].erasure), 1);
    }
    /* 方法自有类型变量遮蔽同名类类型变量（JLS 6.4.1）。 */
    for (int fi = 0; fi < formals.count; fi++)
        ext_map_remove_name(&class_map, formals.items[fi].name);

    ExtTypeMap forced;
    memset(&forced, 0, sizeof(forced));
    int poly_arg[32];
    int poly_count = 0;
    for (int i = 0; i < n && i < argc; i++) {
        if (!args[i] ||
            (!is_poly_expr(args[i]) && args[i]->kind != AST_EX_METHOD_REF &&
             args[i]->kind != AST_EX_LAMBDA))
            continue;
        char var[64];
        int adepth = 0;
        if (!generic_sig_last_type_var(param_sig[i], var, sizeof(var), &adepth))
            continue;
        if (ext_map_find(&class_map, var)) continue;
        if (!ext_map_find(&formals, var)) continue;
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
        if (adepth > 0) {
            if (ret.kind != AST_TY_REF_ARRAY || !ret.cls) continue;
            ret = ast_ty_object(ret.cls);
        }
        int slot = -1;
        for (int fi = 0; fi < forced.count; fi++)
            if (strcmp(forced.items[fi].name, var) == 0) {
                slot = fi;
                break;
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
    if (getenv("CSGC_DEBUG_INFER")) {
        fprintf(stderr, "POLYRET forced=%d", forced.count);
        for (int fi = 0; fi < forced.count; fi++)
            fprintf(stderr, " %s=r%d(k%d cls=%s sig=%s)", forced.items[fi].name,
                    forced.items[fi].resolved, (int)forced.items[fi].type.kind,
                    forced.items[fi].type.cls ? forced.items[fi].type.cls : "-",
                    forced.items[fi].type.sig ? forced.items[fi].type.sig : "-");
        fprintf(stderr, "\n");
    }
    if (forced.count == 0) return;
    for (int fi = 0; fi < forced.count; fi++)
        if (forced.items[fi].resolved != 1) return;

    AstMethod next_m;
    memset(&next_m, 0, sizeof(next_m));
    if (local_generic_apply_method(S, cl, view_sig, args, argc, decl,
                                   &next_m, &forced) != 0)
        return;
    free(m->params);
    free(m->throws_names);
    *m = next_m;
    for (int i = 0; i < poly_count; i++) {
        AstTypeRef ret;
        if (poly_expr_inferred_return(args[poly_arg[i]], &ret))
            poly_expr_refine_return_desc(args[poly_arg[i]], ret);
    }
}

static void ext_generic_infer_poly_returns(Sema *S,
                                           ExternalMethodHit *hit,
                                           const char *view_owner,
                                           const char *view_sig,
                                           AstExpr **args, int argc,
                                           AstMethod *m) {
    if (!hit || !hit->signature || !m || argc <= 0) {
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "POLYRET-ENTER skip hit=%d sig=%s m=%d argc=%d\n",
                    hit != NULL, (hit && hit->signature) ? hit->signature : "-",
                    m != NULL, argc);
        return;
    }
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "POLYRET-ENTER sig=%s argc=%d\n", hit->signature, argc);

    ExtTypeMap class_map;
    ext_generic_decl_map_with_sig(S, view_owner, view_sig,
                                  hit->decl_owner, &class_map);

    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    const char *p = generic_sig_skip_formals(hit->signature);
    generic_sig_collect_formals(hit->signature, &formals);
    for (int fi = 0; fi < formals.count; fi++)
        ext_map_remove_name(&class_map, formals.items[fi].name);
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
        if (!args[i] ||
            (!is_poly_expr(args[i]) && args[i]->kind != AST_EX_METHOD_REF &&
             args[i]->kind != AST_EX_LAMBDA))
            continue;

        char var[64];
        int adepth = 0;
        int glv = generic_sig_last_type_var(param_sig[i], var, sizeof(var), &adepth);
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "POLYRET-ARG i=%d glv=%d var=%s psig=%s\n",
                    i, glv, glv ? var : "-", param_sig[i]);
        if (!glv) {
            const char *ns = NULL, *ne = NULL;
            if (!generic_sig_last_arg_span(param_sig[i], &ns, &ne)) continue;
            AstTypeRef ret;
            if (!poly_expr_inferred_return(args[i], &ret)) continue;
            char rbuf[1024];
            const char *rsig = (ret.sig && ret.sig[0]) ? ret.sig : NULL;
            if (!rsig && build_type_sig(S, &ret, NULL, 0, rbuf, sizeof(rbuf)) &&
                rbuf[0])
                rsig = rbuf;
            if (!rsig) continue;
            ExtTypeMap caller_map;
            infer_local_erasure_map(S, &caller_map);
            ExtTypeMap tmp;
            memset(&tmp, 0, sizeof(tmp));
            generic_sig_collect_formals(hit->signature, &tmp);
            infer_match_seg(S, ns, ne, rsig, rsig + strlen(rsig), &class_map,
                            &tmp, &caller_map, 0);
            for (int ti = 0; ti < tmp.count; ti++) {
                if (tmp.items[ti].resolved != 1) continue;
                const char *tv = tmp.items[ti].name;
                if (ext_map_find(&class_map, tv)) continue;
                if (!ext_map_find(&formals, tv)) continue;
                int fslot = -1;
                for (int fi = 0; fi < forced.count; fi++) {
                    if (strcmp(forced.items[fi].name, tv) == 0) {
                        fslot = fi;
                        break;
                    }
                }
                if (fslot < 0) {
                    if (forced.count >= 32) continue;
                    fslot = forced.count++;
                    memset(&forced.items[fslot], 0, sizeof(forced.items[fslot]));
                    snprintf(forced.items[fslot].name,
                             sizeof(forced.items[fslot].name), "%s", tv);
                    forced.items[fslot].type = tmp.items[ti].type;
                    if (forced.items[fslot].type.cls)
                        forced.items[fslot].type.cls =
                            sema_intern(S, forced.items[fslot].type.cls);
                    forced.items[fslot].resolved = 1;
                } else if (forced.items[fslot].resolved == 1) {
                    forced.items[fslot].type =
                        join_lambda_return(forced.items[fslot].type,
                                           tmp.items[ti].type);
                    if (forced.items[fslot].type.kind == AST_TY_VOID)
                        forced.items[fslot].resolved = 2;
                }
            }
            continue;
        }
        if (ext_map_find(&class_map, var)) continue;
        if (!ext_map_find(&formals, var)) continue;

        /* 目标类型或其它实参已把方法类型变量绑成具体类型时，
           lambda/方法引用返回只作校验，不能再反向覆盖（如 route 的 T 已由
           目标 RouterFunction<ServerResponse> 绑定，不能按 HandlerFunction
           的方法引用返回 Mono<ServerResponse> 改绑成 Mono<ServerResponse>）。 */
        if (i < m->param_count) {
            char tbuf[1024];
            const char *tsig = (m->params[i].type.sig &&
                                m->params[i].type.sig[0])
                                   ? m->params[i].type.sig
                                   : NULL;
            if (!tsig && build_type_sig(S, &m->params[i].type, NULL, 0,
                                        tbuf, sizeof(tbuf)) && tbuf[0])
                tsig = tbuf;
            const char *ts = NULL, *te = NULL;
            if (tsig && generic_sig_last_arg_span(tsig, &ts, &te) &&
                ts < te) {
                const char *q = ts;
                if (*q == '+' || *q == '-') q++;
                int is_obj = (q + 18 <= te &&
                              memcmp(q, "Ljava/lang/Object;", 18) == 0) ||
                             (te - q == 1 && *q == '*');
                /* 未绑定类型变量按声明上界代入后，末级实参不再是 Object，
                   而是该上界（如 orElseThrow 的 Supplier<? extends X> 变成
                   Supplier<? extends Throwable>）。上界仍表示变量未绑定，
                   需要继续用 lambda 返回类型反向推断。 */
                if (!is_obj) {
                    const ExtTypeVar *fv = NULL;
                    for (int fi = 0; fi < formals.count; fi++) {
                        if (strcmp(formals.items[fi].name, var) == 0) {
                            fv = &formals.items[fi];
                            break;
                        }
                    }
                    if (fv && fv->bound && fv->bound[0]) {
                        const char *bend = generic_sig_skip_type(fv->bound);
                        size_t blen = (size_t)(bend - fv->bound);
                        if (blen > 0 && (size_t)(te - q) == blen &&
                            memcmp(q, fv->bound, blen) == 0)
                            is_obj = 1;
                    }
                }
                if (!is_obj) continue;
            }
        }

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
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "POLYRET-RET var=%s ret=%s kind=%d cls=%s sig=%s\n",
                    var, ty_display(ret), (int)ret.kind,
                    ret.cls ? ret.cls : "-", ret.sig ? ret.sig : "-");
        if (adepth > 0) {
            if (ret.kind != AST_TY_REF_ARRAY || !ret.cls) continue;
            ret = ast_ty_object(ret.cls);
        }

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

    /* 泛型 throws 子句（如 <X extends Throwable> ... throws X）：
       若 X 被推理为不受检异常（RuntimeException 等），对应受检异常项不再需要传播。 */
    if (hit && hit->signature && hit->throws_count > 0) {
        const char *tp = generic_sig_skip_formals(hit->signature);
        if (*tp == '(') {
            tp++;
            while (*tp && *tp != ')') tp = generic_sig_skip_type(tp);
            if (*tp == ')') {
                tp++;
                tp = generic_sig_skip_type(tp); /* return type */
                int ti = 0;
                while (tp && *tp == '^' && ti < hit->throws_count) {
                    const char *th = tp + 1;
                    if (th[0] == 'T') {
                        char vn[64];
                        size_t vl = 0;
                        while (th[1 + vl] && th[1 + vl] != ';' &&
                               vl + 1 < sizeof(vn)) {
                            vn[vl] = th[1 + vl];
                            vl++;
                        }
                        vn[vl] = 0;
                        for (int fi = 0; fi < forced.count; fi++) {
                            if (forced.items[fi].resolved == 1 &&
                                strcmp(forced.items[fi].name, vn) == 0 &&
                                is_ref_type(forced.items[fi].type) &&
                                !is_checked_exception_type(
                                    S, forced.items[fi].type)) {
                                hit->throws_names[ti] = NULL;
                                break;
                            }
                        }
                    }
                    tp = generic_sig_skip_type(th);
                    ti++;
                }
            }
        }
    }

    ext_generic_apply_method_ex(S, hit, view_owner, view_sig,
                               args, argc, m, &forced);

    /* 浜屾 apply 鍙洿鏂?AstMethod 褰㈠弬/杩斿洖锛沴ambda/method_ref 鑷韩鐨?       instantiatedMethodType 杩斿洖娈典粛闇€鍚屾锛屽惁鍒欐ˉ鎺ユ弿杩扮浼氬仠鐣欏湪 Object銆?*/
    for (int i = 0; i < poly_count; i++) {
        AstTypeRef ret;
        if (poly_expr_inferred_return(args[poly_arg[i]], &ret))
            poly_expr_refine_return_desc(args[poly_arg[i]], ret);
    }
}

/* ---------- 澶栭儴鎺ュ彛鎶借薄鏂规硶瀹炵幇瀹屾暣鎬?---------- */

typedef struct {
    char *root;   /* 鏈紪璇戝崟鍏冪洿鎺ュ疄鐜扮殑澶栭儴鎺ュ彛锛堥檺瀹氭煡鎵捐捣鐐癸級 */
    char *owner;  /* 鎶借薄鏂规硶鐨勫０鏄庢帴鍙?*/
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
    /* Symtab 缓存：外部接口至多解析一次 */
    const ClassFile *cf = symtab_external_cf(iface, S->classpath);
    if (!cf) return 0;

    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        if (!(mi->access_flags & ACC_ABSTRACT) || (mi->access_flags & ACC_STATIC))
            continue;
        const char *nm = cf_utf8(cf, mi->name_index);
        const char *ds = cf_utf8(cf, mi->desc_index);
        if (!nm || !ds || nm[0] == '<') continue;
        if (ext_iface_req_contains(*reqs, *count, iface, nm, ds)) continue;

        if (*count >= *cap) {
            int ncap = *cap ? *cap * 2 : 8;
            ExtIfaceReq *nreq = realloc(*reqs, (size_t)ncap * sizeof(*nreq));
            if (!nreq) {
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
            return -1;
        }
        (*count)++;
    }

    int base_count = *count;
    ConcreteSig concrete[32];
    int nconcrete = cf_collect_concrete_sigs(cf, concrete, 32);
    char (*parents)[256] = NULL;
    int n = (int)cf->interfaces_count;
    if (n > 0) {
        parents = calloc((size_t)n, sizeof(*parents));
        if (!parents) {
            free(parents);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(cf, cf->interfaces[i]);
            if (p) {
                strncpy(parents[i], p, sizeof(parents[i]) - 1);
                parents[i][sizeof(parents[i]) - 1] = 0;
            }
        }
    }

    for (int i = 0; i < n; i++) {
        if (!parents[i][0]) continue;
        if (ext_iface_collect_abstract(S, parents[i], depth + 1, root,
                                       reqs, count, cap) != 0) {
            free(parents);
            return -1;
        }
    }
    free(parents);
    if (nconcrete > 0 && *count > base_count) {
        int w = base_count;
        for (int k = base_count; k < *count; k++) {
            ExtIfaceReq *r = &(*reqs)[k];
            if (concrete_sig_matches(concrete, nconcrete, r->name, r->desc)) {
                ext_iface_req_free(r);
                continue;
            }
            if (w != k) (*reqs)[w] = *r;
            w++;
        }
        *count = w;
    }
    return 0;
}

/* 澶栭儴鎺ュ彛涔嬮棿鐨?extends 瀛愮被鍨嬪垽鏂紙鍙湅鎺ュ彛缁ф壙鍥撅級銆?*/
/* 将外部接口的方法泛型签名按接口类型实参替换后生成描述符，供抽象方法实现检查。 */
static int ext_iface_desc_from_sig(Sema *S, const char *msig,
                                   const ExtTypeMap *map,
                                   char *out, size_t cap) {
    if (!S || !msig || !map || !out || cap == 0) return 0;
    const char *p = msig;
    if (*p == '<') {
        int depth = 0;
        p++;
        while (*p) {
            if (*p == '<') depth++;
            else if (*p == '>') {
                if (depth == 0) { p++; break; }
                depth--;
            }
            p++;
        }
    }
    if (*p != '(') return 0;
    p++;
    size_t used = 0;
    if (used + 2 >= cap) return 0;
    out[used++] = '(';
    while (*p && *p != ')') {
        AstTypeRef t;
        const char *nxt = NULL;
        if (!generic_sig_parse_type(S, p, map, NULL, &t, &nxt)) return 0;
        if (!nxt || nxt <= p) return 0;
        p = nxt;
        char tb[128];
        const char *d = ty_desc(t, tb, sizeof(tb));
        if (!d) return 0;
        size_t dl = strlen(d);
        if (used + dl + 2 >= cap) return 0;
        memcpy(out + used, d, dl);
        used += dl;
    }
    if (*p != ')') return 0;
    p++;
    AstTypeRef ret;
    const char *nxt = NULL;
    if (!generic_sig_parse_type(S, p, map, NULL, &ret, &nxt)) return 0;
    char tb[128];
    const char *rd = ty_desc(ret, tb, sizeof(tb));
    if (!rd) return 0;
    size_t dl = strlen(rd);
    if (used + dl + 2 >= cap) return 0;
    out[used++] = ')';
    memcpy(out + used, rd, dl);
    used += dl;
    out[used] = 0;
    return 1;
}

/* 由实现类的 implements 接口泛型实参文本构造接口形参表绑定。 */
static int ext_iface_args_map(Sema *S, const AstClass *impl_cl,
                              const char *iface, const char *args_text,
                              ExtTypeMap *out) {
    memset(out, 0, sizeof(*out));
    if (!S || !iface || !args_text || !args_text[0]) return 0;
    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    if (!ext_generic_formal_names(S, iface, &formals) || formals.count <= 0)
        return 0;
    SemTypeVar cvars[128];
    memset(cvars, 0, sizeof(cvars));
    int cn = impl_cl ? sema_collect_class_vars(S, impl_cl, cvars, 128) : 0;
    AstTypeRef actuals[32];
    memset(actuals, 0, sizeof(actuals));
    int an = sema_parse_src_arg_types(S, args_text, cvars, cn, actuals, 32);
    if (an <= 0) return 0;
    for (int i = 0; i < formals.count; i++) {
        AstTypeRef at = (i < an) ? actuals[i]
                                 : ast_ty_object(sema_intern(S, "java/lang/Object"));
        ext_map_put(S, out, formals.items[i].name, at, 1);
    }
    return 1;
}

static int ext_iface_collect_abstract_map(Sema *S, const char *iface,
                                          const ExtTypeMap *class_map,
                                          int has_map, int depth,
                                          const char *root,
                                          ExtIfaceReq **reqs, int *count, int *cap);

static int ext_iface_collect_abstract_typed(Sema *S, const char *iface,
                                            const char *args_text,
                                            const AstClass *impl_cl,
                                            int depth, const char *root,
                                            ExtIfaceReq **reqs, int *count,
                                            int *cap) {
    ExtTypeMap map;
    memset(&map, 0, sizeof(map));
    int has = 0;
    if (args_text && args_text[0])
        has = ext_iface_args_map(S, impl_cl, iface, args_text, &map);
    return ext_iface_collect_abstract_map(S, iface, &map, has, depth, root,
                                          reqs, count, cap);
}

static int ext_iface_collect_abstract_map(Sema *S, const char *iface,
                                          const ExtTypeMap *class_map,
                                          int has_map, int depth,
                                          const char *root,
                                          ExtIfaceReq **reqs, int *count, int *cap) {
    if (depth > 32 || !iface) return 0;
    /* Symtab 缓存：外部接口至多解析一次 */
    const ClassFile *cf = symtab_external_cf(iface, S->classpath);
    if (!cf) return 0;

    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        if (!(mi->access_flags & ACC_ABSTRACT) || (mi->access_flags & ACC_STATIC))
            continue;
        const char *nm = cf_utf8(cf, mi->name_index);
        const char *ds = cf_utf8(cf, mi->desc_index);
        if (!nm || !ds || nm[0] == '<') continue;
        char spec[1024];
        const char *use_ds = ds;
        if (has_map && mi->signature_index) {
            const char *msig = cf_utf8(cf, mi->signature_index);
            if (msig && ext_iface_desc_from_sig(S, msig, class_map,
                                                spec, sizeof(spec)))
                use_ds = spec;
        }
        if (ext_iface_req_contains(*reqs, *count, iface, nm, use_ds)) continue;
        if (*count >= *cap) {
            int ncap = *cap ? *cap * 2 : 8;
            ExtIfaceReq *nreq = realloc(*reqs, (size_t)ncap * sizeof(*nreq));
            if (!nreq) {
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
        r->desc = dup_text(use_ds);
        if (!r->root || !r->owner || !r->name || !r->desc) {
            ext_iface_req_free(r);
            return -1;
        }
        (*count)++;
    }

    char view_sig[1024];
    view_sig[0] = 0;
    {
        const char *csig = cf->signature_index ? cf_utf8(cf, cf->signature_index) : NULL;
        ExtTypeMap formals;
        memset(&formals, 0, sizeof(formals));
        int fn = csig ? generic_sig_collect_formals(csig, &formals) : 0;
        if (has_map && csig && fn > 0) {
            size_t pos = 0;
            int ok = 1;
            int w = snprintf(view_sig, sizeof(view_sig), "L%s", iface);
            if (w < 0 || (size_t)w + 2 >= sizeof(view_sig)) ok = 0;
            else {
                pos = (size_t)w;
                view_sig[pos++] = '<';
                view_sig[pos] = 0;
                for (int i = 0; i < fn; i++) {
                    const ExtTypeVar *v =
                        ext_map_find(class_map, formals.items[i].name);
                    char vbuf[1100];
                    vbuf[0] = 0;
                    if (v && v->resolved == 1 &&
                        (v->type.sig || v->type.cls)) {
                        char tb[1024];
                        const char *ts = NULL;
                        if (v->type.sig && v->type.sig[0]) ts = v->type.sig;
                        else if (build_type_sig(S, &v->type, NULL, 0,
                                                tb, sizeof(tb)) && tb[0])
                            ts = tb;
                        if (!ts) ts = "Ljava/lang/Object;";
                        if (v->wildcard == '+' || v->wildcard == '-')
                            snprintf(vbuf, sizeof(vbuf), "%c%s", v->wildcard, ts);
                        else
                            snprintf(vbuf, sizeof(vbuf), "%s", ts);
                    } else {
                        snprintf(vbuf, sizeof(vbuf), "*");
                    }
                    size_t vl = strlen(vbuf);
                    if (pos + vl + 2 >= sizeof(view_sig)) { ok = 0; break; }
                    memcpy(view_sig + pos, vbuf, vl);
                    pos += vl;
                    view_sig[pos] = 0;
                }
                if (ok) {
                    view_sig[pos++] = '>';
                    view_sig[pos++] = ';';
                    view_sig[pos] = 0;
                }
            }
            if (!ok) view_sig[0] = 0;
        } else {
            snprintf(view_sig, sizeof(view_sig), "L%s;", iface);
        }
    }

    int base_count = *count;
    ConcreteSig concrete[32];
    int nconcrete = 0;
    for (uint16_t i = 0; i < cf->methods_count && nconcrete < 32; i++) {
        const MethodInfo *mi = &cf->methods[i];
        if (mi->access_flags & ACC_ABSTRACT) continue;
        if (mi->access_flags & ACC_STATIC) continue;
        const char *mn = cf_utf8(cf, mi->name_index);
        const char *md = cf_utf8(cf, mi->desc_index);
        if (!mn || !md || mn[0] == '<') continue;
        char spec2[1024];
        const char *use_md = md;
        if (has_map && mi->signature_index) {
            const char *msig2 = cf_utf8(cf, mi->signature_index);
            if (msig2 && ext_iface_desc_from_sig(S, msig2, class_map,
                                                 spec2, sizeof(spec2)))
                use_md = spec2;
        }
        snprintf(concrete[nconcrete].name, sizeof(concrete[nconcrete].name),
                 "%s", mn);
        snprintf(concrete[nconcrete].desc, sizeof(concrete[nconcrete].desc),
                 "%s", use_md);
        nconcrete++;
    }
    char (*parents)[256] = NULL;
    int n = (int)cf->interfaces_count;
    if (n > 0) {
        parents = calloc((size_t)n, sizeof(*parents));
        if (!parents) {
            free(parents);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(cf, cf->interfaces[i]);
            if (p) {
                strncpy(parents[i], p, sizeof(parents[i]) - 1);
                parents[i][sizeof(parents[i]) - 1] = 0;
            }
        }
    }

    for (int i = 0; i < n; i++) {
        if (!parents[i][0]) continue;
        ExtTypeMap pmap;
        memset(&pmap, 0, sizeof(pmap));
        int phas = 0;
        if (view_sig[0] &&
            ext_generic_decl_map_with_sig(S, iface, view_sig, parents[i], &pmap))
            phas = 1;
        if (ext_iface_collect_abstract_map(S, parents[i], &pmap, phas,
                                           depth + 1, root, reqs, count,
                                           cap) != 0) {
            free(parents);
            return -1;
        }
    }
    free(parents);
    if (nconcrete > 0 && *count > base_count) {
        int w = base_count;
        for (int k = base_count; k < *count; k++) {
            ExtIfaceReq *r = &(*reqs)[k];
            if (concrete_sig_matches(concrete, nconcrete, r->name, r->desc)) {
                ext_iface_req_free(r);
                continue;
            }
            if (w != k) (*reqs)[w] = *r;
            w++;
        }
        *count = w;
    }
    return 0;
}

static int ext_iface_is_subtype(Sema *S, const char *sub, const char *sup,
                                int depth) {
    if (depth > 32 || !sub || !sup) return 0;
    if (strcmp(sub, sup) == 0) return 1;

    if (strcmp(sub, sup) == 0) return 1;

    /* Symtab 缓存：外部类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(sub, S->classpath);
    if (!cf) return 0;

    int result = 0;
    for (uint16_t i = 0; i < cf->interfaces_count; i++) {
        const char *p = cf_cp_class_name_at(cf, cf->interfaces[i]);
        if (p && (strcmp(p, sup) == 0 ||
                  ext_iface_is_subtype(S, p, sup, depth + 1))) {
            result = 1;
            break;
        }
    }
    return result;
}

typedef struct {
    char *owner; /* 鏄惧紡澹版槑璇ラ粯璁ゆ柟娉曠殑鎺ュ彛 */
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

/* 鍙敹闆嗘瘡涓帴鍙?class 鏂囦欢涓樉寮忓０鏄庣殑闈?static銆侀潪 private 鍏蜂綋鏂规硶锛?   鐖舵帴鍙ｄ腑鐨勯粯璁ゅ疄鐜扮敱閫掑綊杩涘叆鐖舵帴鍙ｆ椂鏀堕泦锛岄伩鍏嶆妸缁ф壙鏂规硶閲嶅绠楁垚澶氫釜鏉ユ簮銆?*/
static int ext_iface_collect_defaults(Sema *S, const char *iface, int depth,
                                      ExtDefaultMethod **defs, int *count,
                                      int *cap) {
    if (depth > 32 || !iface) return 0;
    /* Symtab 缓存：外部接口至多解析一次 */
    const ClassFile *cf = symtab_external_cf(iface, S->classpath);
    if (!cf) return 0;

    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        uint16_t bad = ACC_ABSTRACT | ACC_STATIC | ACC_PRIVATE;
        if (mi->access_flags & bad) continue;
        const char *nm = cf_utf8(cf, mi->name_index);
        const char *ds = cf_utf8(cf, mi->desc_index);
        if (!nm || !ds || nm[0] == '<') continue;
        if (ext_default_contains(*defs, *count, iface, nm, ds)) continue;

        if (*count >= *cap) {
            int ncap = *cap ? *cap * 2 : 8;
            ExtDefaultMethod *next =
                realloc(*defs, (size_t)ncap * sizeof(*next));
            if (!next) {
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
            return -1;
        }
        (*count)++;
    }

    char (*parents)[256] = NULL;
    int n = (int)cf->interfaces_count;
    if (n > 0) {
        parents = calloc((size_t)n, sizeof(*parents));
        if (!parents) {
            free(parents);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(cf, cf->interfaces[i]);
            if (p) {
                strncpy(parents[i], p, sizeof(parents[i]) - 1);
                parents[i][sizeof(parents[i]) - 1] = 0;
            }
        }
    }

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

/* 鎸?JVMS 鈥滄瀬澶х壒鍖栤€濊涔夎繃婊ゅ悓鍚嶅悓鎻忚堪绗﹂粯璁ゆ柟娉曪細鑻ュ€欓€?j 鐨勬帴鍙ｆ槸鍊欓€?i
   鐨勫瓙鎺ュ彛锛屽垯 i 琚?j 瑕嗙洊锛涜嫢鏌愪釜瀛愭帴鍙ｉ噸鏂板０鏄庝负 abstract锛岀埗鎺ュ彛榛樿瀹炵幇
   涔熶笉鍐嶄綔涓哄彲缁ф壙榛樿鍊欓€夈€傝繑鍥炲墿浣欐瀬澶у€欓€夋暟閲忋€?*/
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

/* 澶栭儴鐖剁被閾句笂鏄惁鏈夊叿浣撳疄渚嬫柟娉曪紙澶栭儴鐖剁被鍙兘瀹炵幇浜嗘煇涓閮ㄦ帴鍙ｏ級銆?*/
static int ext_super_has_concrete(Sema *S, const char *super_name,
                                  const char *name, const char *desc,
                                  int depth) {
    if (depth > 32 || !super_name || strcmp(super_name, "java/lang/Object") == 0)
        return 0;
    /* Symtab 缓存：外部父类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(super_name, S->classpath);
    if (!cf) return 0;

    int found = 0;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *mi = &cf->methods[i];
        const char *nm = cf_utf8(cf, mi->name_index);
        const char *ds = cf_utf8(cf, mi->desc_index);
        if (!nm || !ds || strcmp(nm, name) != 0 || strcmp(ds, desc) != 0)
            continue;
        if (!(mi->access_flags & (ACC_ABSTRACT | ACC_STATIC))) found = 1;
        break;
    }

    char next[256] = {0};
    if (!found) {
        const char *sn = cf_cp_class_name_at(cf, cf->super_class);
        if (sn) {
            strncpy(next, sn, sizeof(next) - 1);
            next[sizeof(next) - 1] = 0;
        }
    }

    if (found) return 1;
    return next[0] ? ext_super_has_concrete(S, next, name, desc, depth + 1) : 0;
}

/* 澶栭儴鐖剁被閾捐嚜韬?implements 鐨勬帴鍙ｄ篃灞炰簬鍏蜂綋瀛愮被蹇呴』婊¤冻鐨勬帴鍙ｉ泦鍚堛€?*/
static int ext_super_collect_ifaces(Sema *S, const char *super_name, int depth,
                                    ExtIfaceReq **reqs, int *count, int *cap,
                                    ExtDefaultMethod **defs, int *dcount,
                                    int *dcap) {
    if (depth > 32 || !super_name || strcmp(super_name, "java/lang/Object") == 0)
        return 0;
    /* Symtab 缓存：外部父类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(super_name, S->classpath);
    if (!cf) return 0;

    char (*ifaces)[256] = NULL;
    int n = (int)cf->interfaces_count;
    if (n > 0) {
        ifaces = calloc((size_t)n, sizeof(*ifaces));
        if (!ifaces) {
            free(ifaces);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            const char *p = cf_cp_class_name_at(cf, cf->interfaces[i]);
            if (p) {
                strncpy(ifaces[i], p, sizeof(ifaces[i]) - 1);
                ifaces[i][sizeof(ifaces[i]) - 1] = 0;
            }
        }
    }

    char next[256] = {0};
    const char *sn = cf_cp_class_name_at(cf, cf->super_class);
    if (sn) {
        strncpy(next, sn, sizeof(next) - 1);
        next[sizeof(next) - 1] = 0;
    }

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

/* 鍏蜂綋绫诲繀椤诲疄鐜板叾鐩存帴/浼犻€掑閮ㄦ帴鍙ｄ腑鐨勬娊璞℃柟娉曪紱鏈湴绫婚摼鎴栧閮ㄧ埗绫讳腑鐨?   鍏蜂綋瀹炵幇銆佷互鍙婂瓙鎺ュ彛鎻愪緵鐨勯粯璁ゆ柟娉曞潎鍙弧瓒炽€?*/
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
            const char *iargs = (k->iface_args && k->iface_args[j])
                                    ? k->iface_args[j] : NULL;
            if (ext_iface_collect_abstract_typed(S, iname, iargs, k, 0, iname,
                                                 &reqs, &count, &cap) != 0 ||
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

    /* 鍏堟鏌ヨ法鎺ュ彛榛樿鏂规硶鍐茬獊銆傜被鑷韩鎴栧閮ㄧ埗绫荤殑鍏蜂綋鏂规硶浼氳鐩栨帴鍙ｉ粯璁ゅ疄鐜帮紝
       鍥犳姝ゆ椂涓嶅啀瑕佹眰澶氫釜榛樿鍊欓€変箣闂村瓨鍦ㄥ敮涓€鏋佸ぇ鐗瑰寲鑰呫€?*/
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
        tmp.name = reqs[i].name; /* 浠呭€熺敤锛宔xternal_desc_to_ast_method 涓嶆寔鏈夋柟娉曞悕 */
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

/* 鏍￠獙澶栭儴鏋勯€犲櫒鐨勮闂潈闄愪笌瀹炲弬锛涙垚鍔熸椂 *out_desc 鎺ョ hit.desc銆?*/
static int check_args_against(Sema *S, AstExpr **args, int arg_count,
                              const AstMethod *callee, int line, int col);

static int check_external_ctor_call(Sema *S, const char *owner, AstExpr **args,
                                    int argc, int line, int col, int reject_abstract,
                                    char **out_desc, int *pack_from,
                                    AstTypeRef *pack_elem, const char *view_sig) {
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
    if (hit.signature)
        ext_generic_apply_method(S, &hit, owner, view_sig, args, argc, &tmp);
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
        char this_sig_buf[1024];
        const char *this_sig = local_self_view_sig(S, this_sig_buf,
                                                   sizeof(this_sig_buf));
        if (this_sig) this_ty.sig = sema_intern(S, this_sig);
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

/* 鎺ユ敹鑰呭叾瀹炴槸鏈紪璇戝崟鍏冮噷鐨勭被鍚嶆椂锛岃繖鏄檺瀹氶潤鎬佽皟鐢?Foo.bar()銆?*/
static int try_unit_static_call(Sema *S, AstExpr *e) {
    if (!e || e->kind != AST_EX_CALL || !e->u.call.receiver || e->u.call.owner) {
        return 0;
    }
    AstExpr *recv = e->u.call.receiver;
    if (recv->kind != AST_EX_NAME || !recv->u.name.name) return 0;
    const char *owner = recv->u.name.name;
    const char *matched = NULL;
    /* 当前类及词法外层类的嵌套类型优先，避免模块里其他同名嵌套类型造成歧义 */
    if (S->cls && S->cls->name) {
        char pref[512];
        snprintf(pref, sizeof(pref), "%s", S->cls->name);
        const char *slash = strrchr(pref, '/');
        const char *seg = slash ? slash + 1 : pref;
        const char *ds = strrchr(seg, '$');
        if (strcmp(ds ? ds + 1 : seg, owner) == 0) matched = S->cls->name;
        if (!matched) {
            for (;;) {
                char cand[600];
                snprintf(cand, sizeof(cand), "%s$%s", pref, owner);
                for (int i = 0; i < S->class_count; i++) {
                    const char *cn = S->classes[i].decl ? S->classes[i].decl->name : NULL;
                    if (cn && strcmp(cn, cand) == 0) { matched = cn; break; }
                }
                if (matched) break;
                char *sl = strrchr(pref, '/');
                char *dl = strrchr(pref, '$');
                if (!dl || (sl && dl < sl)) break;
                *dl = 0;
            }
        }
    }
    for (int i = 0; !matched && i < S->class_count; i++) {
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
    if (!matched) return 0;                                /* 涓嶆槸鏈崟鍏冪殑绫?*/
    if (getenv("CSGC_DEBUG_NAME"))
        fprintf(stderr, "UNIT_CALL owner=%s matched=%s cls=%s\n", owner,
                matched, S->cls && S->cls->name ? S->cls->name : "-");
    if (locals_find(&S->locals, owner) >= 0) return 0;     /* 琚眬閮ㄥ彉閲忛伄钄?*/
    FieldRef fr;
    if (field_lookup(S, S->cls->name, owner, &fr)) return 0; /* 琚瓧娈甸伄钄?*/
    e->u.call.owner = dup_text(matched);
    if (!e->u.call.owner) {
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    e->u.call.receiver = NULL;
    return 1;
}

/* 鍖垮悕绫昏〃杈惧紡缁戝畾锛氭寜瑙ｆ瀽鏈熷悕瀛楋紙$anonN锛変笌鎵€鍦ㄥ灞傜被鍖归厤鐢熸垚鐨勫尶鍚嶇被銆?*/
static int find_anon_class_index(Sema *S, const char *anon_name) {
    if (!S || !S->cls || !anon_name) return -1;
    size_t alen = strlen(anon_name);
    for (int i = 0; i < S->class_count; i++) {
        const AstClass *d = S->classes[i].decl;
        if (!d || !d->is_anonymous || !d->name) continue;
        if (!d->outer_name || !S->cls->name ||
            strcmp(d->outer_name, S->cls->name) != 0)
            continue;
        size_t nlen = strlen(d->name);
        if (nlen >= alen && strcmp(d->name + nlen - alen, anon_name) == 0)
            return i;
    }
    return -1;
}

/* 鍖垮悕绫荤户鎵跨洰鏍囪嫢涓烘帴鍙ｏ紝搴斿啓鍏?interfaces 鍒楄〃鑰屼笉鏄?superclass銆?*/
static void setup_anonymous_bases(Sema *S, AstProgram *program) {
    for (int i = 0; i < program->class_count; i++) {
        AstClass *cl = &program->classes[i];
        if (!cl->is_anonymous || !cl->super_name) continue;
        int is_iface = 0;
        int si = class_index(S, cl->super_name);
        if (si >= 0) {
            is_iface = S->classes[si].decl && S->classes[si].decl->is_interface;
        } else {
            is_iface = classpath_is_interface(S, cl->super_name) == 1;
        }
        if (is_iface) {
            char **ni = realloc(cl->ifaces,
                                (size_t)(cl->iface_count + 1) * sizeof(char *));
            if (!ni) continue;
            cl->ifaces = ni;
            cl->ifaces[cl->iface_count++] = cl->super_name;
            cl->super_name = NULL;
        }
    }
}

/* 绠€鍗曞悕 鈫?瀵煎叆琛ㄤ腑鐨勪簩杩涘埗绫诲悕锛堝崟绫诲瀷瀵煎叆 / 鎸夐渶瀵煎叆 / 闅愬紡 java.lang锛夈€?*/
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
        size_t ilen = strlen(im->name);
        size_t cut = ilen;
        while (cut > 0) {
            size_t p = cut;
            while (p > 0 && im->name[p - 1] != '.') p--;
            if (p == 0) break;
            size_t dot = p - 1;
            size_t k = 0;
            int ok = 1;
            for (size_t j = 0; j < ilen; j++) {
                char ch;
                if (j == dot)
                    ch = '/';
                else if (j > dot)
                    ch = (im->name[j] == '.') ? '$' : im->name[j];
                else
                    ch = (im->name[j] == '.') ? '/' : im->name[j];
                if (k + 1 >= cap) {
                    ok = 0;
                    break;
                }
                buf[k++] = ch;
            }
            if (ok) {
                buf[k] = 0;
                if (cp_has_class(S->classpath, buf)) return buf;
            }
            cut = dot;
        }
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

/* 在 owner 自身或其继承链（含本地/外部父类与接口）上查找嵌套成员类型
   simple（如继承自 AbstractAotProcessor 的 Settings）。命中返回 1 并写入 out。 */
static int sema_inherited_member_walk(Sema *S, const char *owner,
                                      const char *simple, int depth,
                                      char *out, size_t cap) {
    if (!S || !owner || !owner[0] || !simple || !simple[0] || depth > 16)
        return 0;
    char cand[512];
    int n = snprintf(cand, sizeof(cand), "%s$%s", owner, simple);
    if (n > 0 && (size_t)n < sizeof(cand) &&
        cp_has_class(S->classpath, cand)) {
        if (out && cap) snprintf(out, cap, "%s", cand);
        return 1;
    }
    int ci = class_index(S, owner);
    if (ci >= 0 && ci < S->class_count) {
        const AstClass *lc = S->classes[ci].decl;
        if (!lc) return 0;
        if (lc->super_name && strcmp(lc->super_name, owner) != 0 &&
            sema_inherited_member_walk(S, lc->super_name, simple, depth + 1,
                                       out, cap))
            return 1;
        for (int i = 0; lc->ifaces && i < lc->iface_count; i++) {
            if (!lc->ifaces[i] || strcmp(lc->ifaces[i], owner) == 0) continue;
            if (sema_inherited_member_walk(S, lc->ifaces[i], simple, depth + 1,
                                           out, cap))
                return 1;
        }
        return 0;
    }
    if (!strchr(owner, '/')) return 0;
    /* Symtab 缓存：外部父类/接口至多解析一次 */
    const ClassFile *cf = symtab_external_cf(owner, S->classpath);
    if (!cf) return 0;
    char sup[256];
    sup[0] = 0;
    if (cf->super_class > 0 && cf->super_class < cf->cp_count &&
        cf->cp[cf->super_class].tag == 7) {
        const char *sn = cf_utf8(cf, cf->cp[cf->super_class].u.class_ref.name_index);
        if (sn) snprintf(sup, sizeof(sup), "%s", sn);
    }
    char ifaces[32][256];
    int ic = 0;
    for (uint16_t i = 0; i < cf->interfaces_count && ic < 32; i++) {
        uint16_t idx = cf->interfaces[i];
        if (!idx || idx >= cf->cp_count || cf->cp[idx].tag != 7) continue;
        const char *in = cf_utf8(cf, cf->cp[idx].u.class_ref.name_index);
        if (in) snprintf(ifaces[ic++], sizeof(ifaces[0]), "%s", in);
    }
    if (sup[0] && strcmp(sup, owner) != 0 &&
        sema_inherited_member_walk(S, sup, simple, depth + 1, out, cap))
        return 1;
    for (int i = 0; i < ic; i++) {
        if (ifaces[i][0] && strcmp(ifaces[i], owner) == 0) continue;
        if (sema_inherited_member_walk(S, ifaces[i], simple, depth + 1,
                                       out, cap))
            return 1;
    }
    return 0;
}

static int sema_lookup_inherited_member_type(Sema *S, const char *simple,
                                             char *out, size_t cap) {
    if (!S || !S->cls || !simple || strchr(simple, '/') || strchr(simple, '.'))
        return 0;
    const AstClass *cl = S->cls;
    for (int depth = 0; cl && depth < 8; depth++) {
        if (cl->super_name &&
            sema_inherited_member_walk(S, cl->super_name, simple, 0, out, cap))
            return 1;
        for (int i = 0; cl->ifaces && i < cl->iface_count; i++) {
            if (cl->ifaces[i] &&
                sema_inherited_member_walk(S, cl->ifaces[i], simple, 0, out,
                                           cap))
                return 1;
        }
        if (!cl->outer_name) break;
        int oi = class_index(S, cl->outer_name);
        cl = (oi >= 0) ? S->classes[oi].decl : NULL;
    }
    return 0;
}

/* 当前编译单元的包前缀（二进制形式 a/b）；--module 合并程序后
   program->pkg 为 NULL，改由当前类的二进制名截取。 */
static const char *sema_current_pkg(Sema *S, char *buf, size_t cap) {
    if (!S) return NULL;
    if (S->program && S->program->pkg && S->program->pkg[0])
        return S->program->pkg;
    if (!buf || cap == 0 || !S->cls || !S->cls->name) return NULL;
    const char *sl = strrchr(S->cls->name, '/');
    if (!sl) return NULL;
    size_t n = (size_t)(sl - S->cls->name);
    if (n >= cap) return NULL;
    memcpy(buf, S->cls->name, n);
    buf[n] = 0;
    return buf;
}

/* 简单名是否是外部类静态调用的限定名（Util.foo）？*/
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
        /* 同包类：当前包下的简单名（如 javaTemplates 生成的
           SpringBootVersion）优先于 import / java.lang 查找。 */
        char pkg[384];
        const char *pk = sema_current_pkg(S, pkg, sizeof(pkg));
        if (pk && !strchr(owner, '/') && !strchr(owner, '.')) {
            int n = snprintf(resolved, sizeof(resolved), "%s/%s", pk, owner);
            if (n > 0 && (size_t)n < sizeof(resolved) &&
                cp_has_class(S->classpath, resolved))
                owner = resolved;
        }
    }
    if (!cp_has_class(S->classpath, owner)) {
        const char *b = sema_lookup_imported_type(S, owner, resolved,
                                                  sizeof(resolved));
        if (b) owner = b;
    }
    if (!cp_has_class(S->classpath, owner)) {
        if (sema_lookup_inherited_member_type(S, owner, resolved,
                                              sizeof(resolved)))
            owner = resolved;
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

/* 类型字面量的类型：Class<?> 之外保留 Class<T> 的泛型签名（S.class →
   Ljava/lang/Class<LS;>;），供泛型方法实参推断与赋值兼容性使用。 */
static AstTypeRef class_literal_type(Sema *S, const char *name) {
    const char *arg = NULL;
    char refbuf[320];
    if (!name || !name[0]) {
        return ast_ty_object("java/lang/Class");
    }
    if (name[0] == '[') {
        arg = name;
    } else if (!strchr(name, '/') && name[1] == 0) {
        switch (name[0]) {
            case 'I': arg = "Ljava/lang/Integer;"; break;
            case 'J': arg = "Ljava/lang/Long;"; break;
            case 'F': arg = "Ljava/lang/Float;"; break;
            case 'D': arg = "Ljava/lang/Double;"; break;
            case 'Z': arg = "Ljava/lang/Boolean;"; break;
            case 'B': arg = "Ljava/lang/Byte;"; break;
            case 'C': arg = "Ljava/lang/Character;"; break;
            case 'S': arg = "Ljava/lang/Short;"; break;
            case 'V': arg = "Ljava/lang/Void;"; break;
            default: break;
        }
    }
    if (!arg) {
        snprintf(refbuf, sizeof(refbuf), "L%s;", name);
        arg = refbuf;
    }
    char sig[640];
    int n = snprintf(sig, sizeof(sig), "Ljava/lang/Class<%s>;", arg);
    AstTypeRef t = ast_ty_object("java/lang/Class");
    if (n > 0 && (size_t)n < sizeof(sig)) t.sig = sema_intern(S, sig);
    return t;
}

static const char *local_external_super_name(Sema *S, const char *cls_name);
static int local_collect_external_ifaces(Sema *S, const char *cls_name,
                                         char ***out, int *count);

/* 本地类的字段查找沿本地继承链未命中时，到链顶的外部父类/外部接口继续查找
   （如 BootstrapContextClosedEvent 继承外部 ApplicationEvent 访问其
   protected source 字段；实现外部接口的类可直接引用接口常量
   MEDIA_TYPE_ALL_LIST）。 */
static int resolve_local_external_field(Sema *S, const char *cls,
                                        const char *name,
                                        ExternalFieldHit *out) {
    const char *ext = local_external_super_name(S, cls);
    if (ext && resolve_external_field(S, ext, name, out) == 0) return 0;
    char **ifaces = NULL;
    int icount = 0;
    if (local_collect_external_ifaces(S, cls, &ifaces, &icount) != 0) return 1;
    int rc = 1;
    for (int i = 0; i < icount; i++) {
        if (resolve_external_field(S, ifaces[i], name, out) == 0) {
            rc = 0;
            break;
        }
    }
    for (int i = 0; i < icount; i++) free(ifaces[i]);
    free(ifaces);
    return rc;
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

static __attribute__((unused)) int ci_name_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int resolve_expr(Sema *S, AstExpr *e);
static int declare_true_patterns(Sema *S, AstExpr *e);
static int declare_false_patterns(Sema *S, AstExpr *e);
static AstTypeRef catch_common_type(Sema *S, const AstCatch *c) {
    if (!c || c->type_count <= 0 || !c->type_names || !c->type_names[0]) {
        return ast_ty_object("java/lang/Throwable");
    }
    AstTypeRef acc = ast_ty_object(c->type_names[0]);
    for (int i = 1; i < c->type_count; i++) {
        if (!c->type_names[i]) continue;
        acc = reference_lub_type(S, acc, ast_ty_object(c->type_names[i]));
    }
    if (c->type_count > 1) {
        int all_exc = 1;
        int all_unchecked = 1;
        for (int i = 0; i < c->type_count; i++) {
            const char *tn = c->type_names[i];
            const char *b = tn ? strrchr(tn, '/') : NULL;
            b = b ? b + 1 : tn;
            size_t l = b ? strlen(b) : 0;
            if (!(l > 9 && strcmp(b + l - 9, "Exception") == 0))
                all_exc = 0;
            if (!tn || is_checked_exception_type(S, ast_ty_object(tn)))
                all_unchecked = 0;
        }
        /* 全部为 unchecked（RuntimeException / Error 及其子类）时，精确重抛
           不需要方法声明 throws；用 RuntimeException 作为 catch 变量静态类型
           仍保留 Throwable 的成员方法。 */
        if (all_unchecked)
            return ast_ty_object("java/lang/RuntimeException");
        if (acc.kind != AST_TY_OBJECT || !acc.cls ||
            strcmp(acc.cls, "java/lang/Object") == 0)
            acc = ast_ty_object(all_exc ? "java/lang/Exception"
                                        : "java/lang/Throwable");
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
    /* 璋冪敤鏂瑰凡纭璇ョ被鍨嬫槸 Throwable锛堟簮鐮?throw/throws 鏍￠獙锛屾垨澶栭儴鏂规硶鐨?       Exceptions 灞炴€э級锛汻untimeException / Error 瀛愭爲涔嬪涓€寰嬫寜鍙楁寮傚父澶勭悊銆?*/
    if (binary_is_subtype_named(S, t.cls, "java/lang/RuntimeException", 0) ||
        binary_is_subtype_named(S, t.cls, "RuntimeException", 0))
        return 0;
    if (binary_is_subtype_named(S, t.cls, "java/lang/Error", 0) ||
        binary_is_subtype_named(S, t.cls, "Error", 0))
        return 0;
    return 1;
}

/* 寮傚父鏄惁琚綋鍓嶆柟娉?throws 瀛愬彞鎴栧灞?try 鐨勬煇涓?catch 鍚告敹銆?*/
static int exception_handled_type(Sema *S, AstTypeRef ex) {
    if (ex.kind != AST_TY_OBJECT || !ex.cls) return 1;
    char exvar[64];
    int has_exvar = ex.sig && generic_sig_var_name(ex.sig, exvar,
                                                   sizeof(exvar));
    if (has_exvar && S->method) {
        for (int i = 0; i < S->method->throws_count; i++) {
            const char *tn = S->method->throws_names[i];
            if (tn && strcmp(tn, exvar) == 0) return 1;
        }
    }
    for (int ti = S->try_depth - 1; ti >= 0; ti--) {
        const AstCatch *cs = S->try_ctx[ti].catches;
        int n = S->try_ctx[ti].count;
        for (int ci = 0; ci < n; ci++) {
            for (int k = 0; k < cs[ci].type_count; k++) {
                const char *tn = cs[ci].type_names[k];
                if (!tn) continue;
                if (strcmp(tn, "java/lang/Exception") == 0 ||
                    strcmp(tn, "Exception") == 0 ||
                    strcmp(tn, "java/lang/Throwable") == 0 ||
                    strcmp(tn, "Throwable") == 0)
                    return 1;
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
    for (int i = 0; i < S->lambda_throws_count; i++) {
        const char *tn = S->lambda_throws_names[i];
        if (!tn) continue;
        if (binary_is_subtype_named(S, ex.cls, tn, 0)) return 1;
    }
    return 0;
}

static int check_checked_exception_type(Sema *S, AstTypeRef t, int line, int col) {
    if (S->method && S->method->suppress_checked_throws) return 0;
    if (!is_checked_exception_type(S, t)) return 0;
    if (exception_handled_type(S, t)) return 0;
    /* Bytecode verification does not enforce Java checked-exception rules.
       Generic throws inference (e.g. <Ex extends Exception>) can be incomplete;
       lenient pig compilation may continue and emit the actual runtime throw. */
    if (lenient_generic_erasure_enabled()) {
        if (getenv("CSGC_DEBUG_GENERIC_ERASURE")) {
            fprintf(stderr, "LENIENT_UNREPORTED_EXCEPTION line=%d col=%d cls=%s\n",
                    line, col, t.cls ? t.cls : "-");
        }
        return 0;
    }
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

/* TWR 闅愬紡 close() 鐨勫彈妫€寮傚父浼犳挱妫€鏌ャ€俽t 閲岀殑 AutoCloseable 绫绘枃浠舵殏鏈啓
   Exceptions 灞炴€э紝鍥犳瀵瑰０鏄?owner 涓?AutoCloseable 涓旀棤寮傚父琛ㄧ殑鎯呭喌
   鎸?JLS 璇箟琛ュ洖 throws Exception銆?*/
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

/* 将表达式位置的限定类型名链（Outer / Outer.Inner）解析为二进制类名；
   基名被局部变量或字段遮蔽时不视为类型。成功返回 malloc 字符串，否则 NULL。 */
static char *resolve_type_qualifier_chain(Sema *S, const AstExpr *q) {
    if (!S || !q) return NULL;
    if (q->kind == AST_EX_NAME) {
        const char *nm = q->u.name.name;
        if (!nm || !nm[0]) return NULL;
        if (locals_find(&S->locals, nm) >= 0) return NULL;
        if (S->cls && S->cls->name) {
            FieldRef fr;
            if (field_lookup(S, S->cls->name, nm, &fr)) return NULL;
        }
        if (strchr(nm, '/')) {
            if (class_index(S, nm) >= 0 || cp_has_class(S->classpath, nm))
                return dup_text(nm);
            return NULL;
        }
        char buf[512];
        const char *pk = sema_current_pkg(S, buf, sizeof(buf));
        char pkg_buf[512];
        if (pk && pk[0]) {
            int n = snprintf(pkg_buf, sizeof(pkg_buf), "%s/%s", pk, nm);
            if (n > 0 && (size_t)n < sizeof(pkg_buf) &&
                class_index(S, pkg_buf) >= 0)
                return dup_text(pkg_buf);
        }
        if (class_index(S, nm) >= 0) return dup_text(nm);
        char cp_buf[512];
        const char *imp = sema_lookup_imported_type(S, nm, cp_buf, sizeof(cp_buf));
        if (imp) return dup_text(imp);
        if (cp_has_class(S->classpath, nm)) return dup_text(nm);
        /* java.lang 隐式导入（如 StackWalker.StackFrame::m）。 */
        {
            char jl_buf[512];
            int jn = snprintf(jl_buf, sizeof(jl_buf), "java/lang/%s", nm);
            if (jn > 0 && (size_t)jn < sizeof(jl_buf) &&
                (class_index(S, jl_buf) >= 0 ||
                 cp_has_class(S->classpath, jl_buf)))
                return dup_text(jl_buf);
        }
        if (pk && pk[0]) {
            int n = snprintf(pkg_buf, sizeof(pkg_buf), "%s/%s", pk, nm);
            if (n > 0 && (size_t)n < sizeof(pkg_buf) &&
                cp_has_class(S->classpath, pkg_buf))
                return dup_text(pkg_buf);
        }
        /* 当前类及词法外层类的成员类型优先（JLS 6.5.5.1），避免模块中
           其他类存在同名嵌套类型时被“唯一简单名”规则误伤。 */
        if (S->cls && S->cls->name) {
            const char *cur = S->cls->name;
            const char *lastseg = strrchr(cur, '/');
            lastseg = lastseg ? lastseg + 1 : cur;
            const char *ds = strrchr(lastseg, '$');
            const char *simple_self = ds ? ds + 1 : lastseg;
            if (strcmp(simple_self, nm) == 0) return dup_text(cur);
            char cur_buf[512];
            snprintf(cur_buf, sizeof(cur_buf), "%s", cur);
            for (;;) {
                char cand[600];
                snprintf(cand, sizeof(cand), "%s$%s", cur_buf, nm);
                if (class_index(S, cand) >= 0) return dup_text(cand);
                char *slash = strrchr(cur_buf, '/');
                char *dollar = strrchr(cur_buf, '$');
                if (!dollar || (slash && dollar < slash)) break;
                *dollar = 0;
            }
        }
        /* 模块内唯一简单名（跨包引用经 import 已先命中；这里兜底同单元类） */
        const char *matched = NULL;
        for (int i = 0; i < S->class_count; i++) {
            const AstClass *d = S->classes[i].decl;
            if (!d || !d->name || d->is_local || d->is_anonymous) continue;
            const char *sl = strrchr(d->name, '/');
            const char *simple = sl ? sl + 1 : d->name;
            if (strcmp(simple, nm) == 0) {
                if (matched && strcmp(matched, d->name) != 0) {
                    matched = NULL;
                    break;
                }
                matched = d->name;
            }
        }
        if (matched) return dup_text(matched);
        return NULL;
    }
    if (q->kind == AST_EX_FIELD && q->u.field.object && q->u.field.name) {
        char *base = resolve_type_qualifier_chain(S, q->u.field.object);
        if (!base) return NULL;
        size_t need = strlen(base) + strlen(q->u.field.name) + 2;
        char *full = malloc(need);
        if (!full) {
            free(base);
            return NULL;
        }
        snprintf(full, need, "%s$%s", base, q->u.field.name);
        if (class_index(S, full) >= 0 || cp_has_class(S->classpath, full)) {
            free(base);
            return full;
        }
        free(full);
        free(base);
        return NULL;
    }
    return NULL;
}

static int sema_dotted_binary_class(Sema *S, const char *dotted,
                                    char *out, size_t cap);

/* 在静态导入的宿主类上查找名为 name 的静态字段。找到返回 1，未找到返回 0。 */
static int static_import_field_in(Sema *S, const char *owner, const char *name,
                                  AstTypeRef *ty, int *access) {
    if (!S || !owner || !name || !ty || !access) return 0;
    int ci = class_index(S, owner);
    if (ci >= 0) {
        FieldRef fr;
        if (!field_lookup(S, owner, name, &fr) || !fr.field->is_static) return 0;
        *ty = fr.field->type;
        *access = fr.field->access;
        return 1;
    }
    ExternalFieldHit fh;
    memset(&fh, 0, sizeof(fh));
    if (resolve_external_field(S, owner, name, &fh) != 0) return 0;
    if (!fh.is_static) {
        external_field_hit_free(&fh);
        return 0;
    }
    *ty = ext_generic_field_type(S, fh.decl_owner, NULL, &fh);
    *access = fh.access;
    external_field_hit_free(&fh);
    return 1;
}

/* import static Type.FIELD / Type.* 引入的静态字段，按简单名解析。
   例如 MasterDataSourceProvider 使用静态导入的 DS_MASTER。 */
static int resolve_static_import_field(Sema *S, AstExpr *e) {
    if (!S || !S->program || !e || !e->u.name.name) return 0;
    char chosen[512];
    AstTypeRef chosen_ty;
    int chosen_access = 0;
    int found = 0;
    chosen[0] = 0;
    for (int pass = 0; pass < 2 && !found; pass++) {
        for (int i = 0; i < S->program->import_count; i++) {
            const AstImport *im = &S->program->imports[i];
            char dotted[512];
            char owner[512];
            AstTypeRef ty;
            int access = 0;
            if (!im || !im->is_static || !im->name) continue;
            if (pass == 0 && im->is_wildcard) continue;
            if (pass == 1 && !im->is_wildcard) continue;
            if (!im->is_wildcard) {
                const char *dot = strrchr(im->name, '.');
                if (!dot || strcmp(dot + 1, e->u.name.name) != 0) continue;
                size_t n = (size_t)(dot - im->name);
                if (n >= sizeof(dotted)) continue;
                memcpy(dotted, im->name, n);
                dotted[n] = 0;
            } else {
                snprintf(dotted, sizeof(dotted), "%s", im->name);
            }
            if (!sema_dotted_binary_class(S, dotted, owner, sizeof(owner)))
                continue;
            if (!static_import_field_in(S, owner, e->u.name.name, &ty, &access))
                continue;
            if (found && strcmp(chosen, owner) != 0) {
                fail_at(S, e->line, e->col, "ambiguous static import");
                return -1;
            }
            snprintf(chosen, sizeof(chosen), "%s", owner);
            chosen_ty = ty;
            chosen_access = access;
            found = 1;
        }
    }
    if (!found) return 0;
    if (access_check(S, chosen_access, chosen, e->u.name.name,
                     e->line, e->col) != 0)
        return -1;
    e->u.name.is_field = 1;
    e->u.name.owner = dup_text(chosen);
    if (!e->u.name.owner) {
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    e->ty = chosen_ty;
    return 1;
}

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
            /* parser 鏆傚瓨婧愮被鍨嬪悕锛堝彲甯?[] 鍚庣紑锛夛紱杩欓噷瑙勮寖鎴?JVM 浜岃繘鍒跺悕 */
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
                /* 鍚嶇О瑙ｆ瀽闃舵宸叉寜 classpath 褰掍竴杩囩殑浜岃繘鍒剁被鍚嶏紱鏁扮粍缁村凡鍦ㄤ笂闈㈠墺绂汇€?*/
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
            e->ty = class_literal_type(S, out);
            return 0;
        }
        case AST_EX_CAST: {
            if (resolve_expr(S, e->u.typeop.operand) != 0) return -1;
            /* 鍩烘湰绫诲瀷寮鸿浆淇濈暀鍏抽敭瀛楋紱寮曠敤寮鸿浆瑙勮寖鎴愪簩杩涘埗鍚?*/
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
            /* 实例字段初始化表达式里的 this（如 new 内部类时插入的外层实例实参） */
            if (e->u.name.name && strcmp(e->u.name.name, "this") == 0 &&
                S->in_instance_field_init && S->cls && S->cls->name) {
                e->u.name.is_field = 0;
                e->ty = ast_ty_object(S->cls->name);
                lambda_note_this(S);
                return 0;
            }
            FieldRef fr;
            if (!field_lookup(S, S->cls->name, e->u.name.name, &fr)) {
                /* 本地类继承外部父类时，可从外部父类链继承字段
                   （如 AbstractPatternConverter.LOGGER）。 */
                ExternalFieldHit efh;
                memset(&efh, 0, sizeof(efh));
                int erc = resolve_local_external_field(S, S->cls->name,
                                                       e->u.name.name, &efh);
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr, "EXTFIELD name=%s cls=%s ext=%s rc=%d\n",
                            e->u.name.name ? e->u.name.name : "-",
                            S->cls && S->cls->name ? S->cls->name : "-",
                            local_external_super_name(S, S->cls->name)
                                ? local_external_super_name(S, S->cls->name) : "-", erc);
                if (erc == 0) {
                    int is_st = efh.is_static;
                    if (!efh.is_static) {
                        if ((!S->method && !S->in_instance_field_init) ||
                            (S->method && S->method->is_static)) {
                            external_field_hit_free(&efh);
                            fail_at(S, e->line, e->col,
                                    "instance field in static context");
                            return -1;
                        }
                        /* 继承自外部父类的实例字段（如 ServiceImpl.baseMapper）
                           改写为 this.<field>，保留外部声明类与擦除描述符，
                           供 lower/codegen 生成正确的 getfield 与泛型强转。 */
                        char *nm = e->u.name.name;
                        AstExpr *th = synthetic_this_expr(S, e->line, e->col);
                        if (!th) {
                            external_field_hit_free(&efh);
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        lambda_note_this(S);
                        memset(&e->u.field, 0, sizeof(e->u.field));
                        e->kind = AST_EX_FIELD;
                        e->u.field.object = th;
                        e->u.field.name = nm;
                        e->u.field.decl_owner = dup_text(efh.decl_owner);
                        e->u.field.desc = dup_text(efh.desc);
                        e->u.field.is_static = 0;
                        e->u.field.via_instance = 0;
                        e->ty = ext_generic_field_type(S,
                                    S->cls ? S->cls->name : efh.decl_owner,
                                    NULL, &efh);
                        external_field_hit_free(&efh);
                        if (!e->u.field.decl_owner || !e->u.field.desc) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        return 0;
                    }
                    e->u.name.is_field = 1;
                    e->ty = ext_generic_field_type(S, efh.decl_owner, NULL, &efh);
                    if (is_st)
                        e->u.name.owner = dup_text(efh.decl_owner);
                    external_field_hit_free(&efh);
                    if (is_st && !e->u.name.owner) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    return 0;
                }
                /* 闈?static 鎴愬憳鍐呴儴绫伙細鎸夎瘝娉曞灞傜被鏌ユ壘瀛楁锛屾敼鍐欎负
                   this.this$0.<field>銆?*/
                const AstClass *ac = S->cls;
                if (ac && ac->outer_name && !ac->is_local &&
                    (!ac->is_anonymous || ac->has_outer_this) &&
                    !ac->is_static_nested) {
                    FieldRef ofr;
                    if (field_lookup(S, ac->outer_name, e->u.name.name, &ofr)) {
                        if (ofr.field->is_static) {
                            /* 外层 static 字段按限定静态字段访问（Outer.FIELD），
                               不能改写成 this.this$0.FIELD（那会被判「静态字段通过实例访问」）。 */
                            if (access_check(S, ofr.field->access,
                                             ofr.owner->name, e->u.name.name,
                                             e->line, e->col) != 0)
                                return -1;
                            e->u.name.is_field = 1;
                            e->u.name.owner = dup_text(ofr.owner->name);
                            if (!e->u.name.owner) {
                                fail_at(S, e->line, e->col, "out of memory");
                                return -1;
                            }
                            e->ty = ofr.field->type;
                            return 0;
                        }
                        char *fname = e->u.name.name; /* 杞Щ缁欏灞傚瓧娈佃闂?*/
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
                /* 成员/静态嵌套类按词法外层链访问外层类的静态字段
                   （如 SpringApplicationBannerPrinterRuntimeHints 引用外层
                   DEFAULT_BANNER_LOCATION）。非静态外层字段需要外部实例，
                   仍走上面的 this$0 改写或报错。 */
                {
                    const AstClass *oc = S->cls;
                    int guard = 0;
                    while (oc && oc->outer_name && guard++ < 8) {
                        FieldRef ofr;
                        if (field_lookup(S, oc->outer_name, e->u.name.name,
                                         &ofr)) {
                            if (!ofr.field->is_static) break;
                            if (access_check(S, ofr.field->access,
                                             ofr.owner->name, e->u.name.name,
                                             e->line, e->col) != 0)
                                return -1;
                            e->u.name.is_field = 1;
                            e->u.name.owner = dup_text(ofr.owner->name);
                            if (!e->u.name.owner) {
                                fail_at(S, e->line, e->col, "out of memory");
                                return -1;
                            }
                            e->ty = ofr.field->type;
                            return 0;
                        }
                        int oi = class_index(S, oc->outer_name);
                        oc = (oi >= 0) ? S->classes[oi].decl : NULL;
                    }
                }
                /* 静态导入字段：import static Type.FIELD / Type.* */
                {
                    int sir = resolve_static_import_field(S, e);
                    if (sir != 0) return sir < 0 ? -1 : 0;
                }
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr,
                            "DEBUG_NAME class=%s method=%s expr=%s line=%d col=%d\n",
                            S->cls && S->cls->name ? S->cls->name : "?",
                            S->method && S->method->name ? S->method->name : "?",
                            e->u.name.name ? e->u.name.name : "?", e->line,
                            e->col);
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
                /* 璁颁笅澹版槑绫伙細鎺ュ彛甯搁噺琚疄鐜扮被缁ф壙鏃讹紝getstatic 鐨?owner
                   蹇呴』鏄湡姝ｅ０鏄庡畠鐨勬帴鍙ｏ紝鍚﹀垯鍒濆鍖栫殑鏄敊鐨勭被鍨?*/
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
            /* super 鐨勭被鍨嬪氨鏄洿鎺ョ埗绫伙細鏂规硶/瀛楁瑙ｆ瀽閮戒粠鐖剁被寮€濮嬫壘 */
            lambda_note_this(S);
            e->ty = ast_ty_object(S->cls && S->cls->super_name ? S->cls->super_name
                                                               : "java/lang/Object");
            return 0;
        case AST_EX_IFACE_SUPER:
            /* I.super 鐨勯潤鎬佺被鍨嬪氨鏄?I锛涘悎娉曟€у湪璋冪敤鐐规鏌ワ紙JLS 15.12.1锛?*/
            lambda_note_this(S);
            e->ty = ast_ty_object(e->u.iface_super);
            return 0;
        case AST_EX_NEW_OBJECT: {
            const char *cls = e->u.new_object.cls;
            if (!cls) {
                fail_at(S, e->line, e->col, "unknown class in object creation");
                return -1;
            }
            if (e->u.new_object.is_anonymous && e->u.new_object.anon_name) {
                int ai = find_anon_class_index(S, e->u.new_object.anon_name);
                if (ai < 0) {
                    fail_at(S, e->line, e->col, "anonymous class was not generated");
                    return -1;
                }
                if (!e->u.new_object.anon_base)
                    e->u.new_object.anon_base = dup_text(cls);
                free(e->u.new_object.cls);
                e->u.new_object.cls = dup_text(S->classes[ai].decl->name);
                if (!e->u.new_object.cls) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return -1;
                }
                cls = e->u.new_object.cls;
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
                (S->classes[ci].decl->is_local || S->classes[ci].decl->is_anonymous) &&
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
                (!S->classes[ci].decl->is_anonymous ||
                 S->classes[ci].decl->has_outer_this) &&
                !S->classes[ci].decl->is_static_nested) {
                /* 鎴愬憳鍐呴儴绫绘瀯閫犲櫒闅愬紡棣栧弬鏄灞傚疄渚嬶細qualifier 浼樺厛锛屽惁鍒?this */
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
                    /* 目标内部类可能处于更外层的词法层：沿 this$0 链取出
                       正确的外层实例（例如在内部类 Processor 里 new 同类时
                       需要 this.this$0 作为隐式外层实参）。 */
                    const char *want_outer = S->classes[ci].decl->outer_name;
                    const AstClass *cur = S->cls;
                    int guard = 0;
                    while (cur && cur->name && want_outer &&
                           strcmp(cur->name, want_outer) != 0 && guard++ < 16) {
                        if (!cur->outer_name || cur->is_static_nested ||
                            (cur->is_anonymous && !cur->has_outer_this))
                            break;
                        AstExpr *fa = ast_alloc_expr();
                        if (!fa) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        fa->kind = AST_EX_FIELD;
                        fa->line = e->line;
                        fa->col = e->col;
                        fa->u.field.object = outer;
                        fa->u.field.name = dup_text("this$0");
                        if (!fa->u.field.name) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        outer = fa;
                        int oi2 = class_index(S, cur->outer_name);
                        cur = (oi2 >= 0) ? S->classes[oi2].decl : NULL;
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
            /* 限定 this：Outer.this（解析器把 `.this` 构造成字段访问）。
               当前类自身等价于 this；词法外层类改写为 this.this$0... 链。 */
            if (e->u.field.name && strcmp(e->u.field.name, "this") == 0 &&
                e->u.field.object &&
                e->u.field.object->kind != AST_EX_SUPER) {
                char *qcls = resolve_type_qualifier_chain(S, e->u.field.object);
                if (!qcls) {
                    fail_at(S, e->line, e->col,
                            "unknown enclosing class for qualified this");
                    return -1;
                }
                if (S->cls && S->cls->name &&
                    strcmp(S->cls->name, qcls) == 0) {
                    char *lit = e->u.field.name;
                    e->kind = AST_EX_NAME;
                    e->u.name.name = lit;
                    e->u.name.is_field = 0;
                    e->u.name.owner = NULL;
                    free(qcls);
                    return resolve_expr(S, e);
                }
                int hops = 0;
                const AstClass *cur = S->cls;
                while (cur && cur->name && strcmp(cur->name, qcls) != 0) {
                    FieldRef tf;
                    if (!cur->outer_name ||
                        !field_lookup(S, cur->name, "this$0", &tf)) {
                        cur = NULL;
                        break;
                    }
                    int oi = class_index(S, cur->outer_name);
                    cur = (oi >= 0) ? S->classes[oi].decl : NULL;
                    hops++;
                    if (hops > 16) { cur = NULL; break; }
                }
                if (!cur || !cur->name || strcmp(cur->name, qcls) != 0 ||
                    hops <= 0) {
                    free(qcls);
                    fail_at(S, e->line, e->col,
                            "qualified this requires an enclosing class");
                    return -1;
                }
                free(qcls);
                AstExpr *base = ast_alloc_expr();
                if (!base) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return -1;
                }
                base->kind = AST_EX_NAME;
                base->line = e->line;
                base->col = e->col;
                base->u.name.name = dup_text("this");
                if (!base->u.name.name) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return -1;
                }
                AstExpr *link = base;
                for (int i = 0; i < hops; i++) {
                    AstExpr *node;
                    if (i == hops - 1) {
                        node = e;
                    } else {
                        node = ast_alloc_expr();
                        if (!node) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return -1;
                        }
                        node->line = e->line;
                        node->col = e->col;
                    }
                    node->kind = AST_EX_FIELD;
                    node->u.field.object = link;
                    node->u.field.name = dup_text("this$0");
                    node->u.field.is_static = 0;
                    node->u.field.decl_owner = NULL;
                    node->u.field.desc = NULL;
                    if (!node->u.field.name) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return -1;
                    }
                    link = node;
                }
                return resolve_expr(S, e);
            }
            /* Type.NAME锛氶檺瀹氱被鍨嬪悕璁块棶闈欐€佸瓧娈碉紙鎺ュ彛甯搁噺涔熸槸杩欐潯璺級 */
            AstExpr *obj = e->u.field.object;
            /* 嵌套类型限定名：Banner.Mode.CONSOLE（QualifiedType.StaticField）。 */
            if (obj && obj->kind == AST_EX_FIELD) {
                char *qowner = resolve_type_qualifier_chain(S, obj);
                if (qowner) {
                    int qci = class_index(S, qowner);
                    if (qci >= 0) {
                        FieldRef qfr;
                        if (field_lookup(S, qowner, e->u.field.name, &qfr) &&
                            qfr.field->is_static) {
                            if (access_check(S, qfr.field->access, qfr.owner->name,
                                             e->u.field.name, e->line, e->col) != 0) {
                                free(qowner);
                                return -1;
                            }
                            e->u.field.is_static = 1;
                            free(e->u.field.decl_owner);
                            e->u.field.decl_owner = dup_text(qfr.owner->name);
                            if (!e->u.field.decl_owner) {
                                free(qowner);
                                fail_at(S, e->line, e->col, "out of memory");
                                return -1;
                            }
                            e->ty = qfr.field->type;
                            free(qowner);
                            return 0;
                        }
                    } else {
                        ExternalFieldHit qfh;
                        if (resolve_external_field(S, qowner, e->u.field.name,
                                                   &qfh) == 0) {
                            if (!qfh.is_static) {
                                external_field_hit_free(&qfh);
                                free(qowner);
                                fail_at(S, e->line, e->col,
                                        "unknown static field");
                                return -1;
                            }
                            if (access_check(S, qfh.access, qfh.decl_owner,
                                             e->u.field.name, e->line, e->col) != 0) {
                                external_field_hit_free(&qfh);
                                free(qowner);
                                return -1;
                            }
                            e->u.field.is_static = 1;
                            e->ty = ext_generic_field_type(S, qowner, NULL, &qfh);
                            free(e->u.field.decl_owner);
                            free(e->u.field.desc);
                            e->u.field.decl_owner = dup_text(qfh.decl_owner);
                            e->u.field.desc = dup_text(qfh.desc);
                            external_field_hit_free(&qfh);
                            free(qowner);
                            if (!e->u.field.decl_owner) {
                                fail_at(S, e->line, e->col, "out of memory");
                                return -1;
                            }
                            return 0;
                        }
                    }
                    free(qowner);
                    fail_at(S, e->line, e->col, "unknown static field");
                    return -1;
                }
            }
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
            /* 接收者的类型尚未在 resolve 阶段确定（例如链式调用 H.valueOf(x).v）：
               延迟到 typecheck 的 AST_EX_FIELD 分支完成字段解析。 */
            if (ot.kind == AST_TY_VOID || (ot.kind == AST_TY_OBJECT && !ot.cls))
                return 0;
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
                    /* JLS 15.11.1：实例限定的静态字段访问合法，先求值接收者。 */
                    if (access_check(S, fh.access, fh.decl_owner,
                                     e->u.field.name, e->line, e->col) != 0) {
                        external_field_hit_free(&fh);
                        return -1;
                    }
                    e->u.field.is_static = 1;
                    e->u.field.via_instance = 1;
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
                ExternalFieldHit efh;
                if (ot.kind == AST_TY_OBJECT && ot.cls &&
                    resolve_local_external_field(S, ot.cls, e->u.field.name,
                                                 &efh) == 0) {
                    if (efh.is_static) {
                        /* JLS 15.11.1：实例限定的静态字段访问合法，先求值接收者。 */
                        if (access_check(S, efh.access, efh.decl_owner,
                                         e->u.field.name, e->line, e->col) != 0) {
                            external_field_hit_free(&efh);
                            return -1;
                        }
                        e->u.field.is_static = 1;
                        e->u.field.via_instance = 1;
                        e->ty = ext_generic_field_type(S, efh.decl_owner, NULL, &efh);
                        free(e->u.field.decl_owner);
                        free(e->u.field.desc);
                        e->u.field.decl_owner = dup_text(efh.decl_owner);
                        e->u.field.desc = dup_text(efh.desc);
                        external_field_hit_free(&efh);
                        return 0;
                    }
                    if (access_check(S, efh.access, efh.decl_owner,
                                     e->u.field.name, e->line, e->col) != 0) {
                        external_field_hit_free(&efh);
                        return -1;
                    }
                    e->ty = ext_generic_field_type(S, efh.decl_owner, NULL, &efh);
                    free(e->u.field.decl_owner);
                    free(e->u.field.desc);
                    e->u.field.decl_owner = dup_text(efh.decl_owner);
                    e->u.field.desc = dup_text(efh.desc);
                    external_field_hit_free(&efh);
                    return 0;
                }
                char msg[160];
                snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                         e->u.field.name ? e->u.field.name : "?");
                fail_at(S, e->line, e->col, msg);
                return -1;
            }
            if (fr.field->is_static) {
                /* JLS 15.11.1：实例限定的静态字段访问合法，先求值接收者。 */
                if (access_check(S, fr.field->access, fr.owner->name,
                                 e->u.field.name, e->line, e->col) != 0) {
                    return -1;
                }
                e->u.field.is_static = 1;
                e->u.field.via_instance = 1;
                e->ty = fr.field->type;
                free(e->u.field.decl_owner);
                e->u.field.decl_owner = dup_text(fr.owner->name);
                return 0;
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
            return resolve_expr(S, e->u.operand);
        case AST_EX_ARRAY_LENGTH: {
            if (resolve_expr(S, e->u.operand) != 0) return -1;
            AstExpr *aop = e->u.operand;
            if (aop && aop->kind == AST_EX_NAME && aop->u.name.name &&
                strcmp(aop->u.name.name, "this") == 0 && S->cls) {
                FieldRef lfr;
                if (field_lookup(S, S->cls->name, "length", &lfr)) {
                    e->kind = AST_EX_FIELD;
                    e->u.field.object = aop;
                    e->u.field.name = dup_text("length");
                    e->u.field.is_static = 0;
                    e->u.field.decl_owner = NULL;
                    e->u.field.desc = NULL;
                    return resolve_expr(S, e);
                }
            }
            return 0;
        }
        case AST_EX_BIN:
            if (resolve_expr(S, e->u.bin.lhs) != 0) return -1;
            return resolve_expr(S, e->u.bin.rhs);
        case AST_EX_CMP:
            if (resolve_expr(S, e->u.cmp.lhs) != 0) return -1;
            return resolve_expr(S, e->u.cmp.rhs);
        case AST_EX_LOGIC: {
            if (resolve_expr(S, e->u.logic.lhs) != 0) return -1;
            if (scope_push(S, S->locals.count) != 0) return -1;
            if (e->u.logic.op == AST_LOGI_AND)
                declare_true_patterns(S, e->u.logic.lhs);
            else
                declare_false_patterns(S, e->u.logic.lhs);
            if (resolve_expr(S, e->u.logic.rhs) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            return 0;
        }
        case AST_EX_COND:
            if (resolve_expr(S, e->u.cond.cond) != 0) return -1;
            if (scope_push(S, S->locals.count) != 0) return -1;
            if (declare_true_patterns(S, e->u.cond.cond) != 0) {
                scope_pop(S);
                return -1;
            }
            if (resolve_expr(S, e->u.cond.then_expr) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            if (scope_push(S, S->locals.count) != 0) return -1;
            if (declare_false_patterns(S, e->u.cond.cond) != 0) {
                scope_pop(S);
                return -1;
            }
            if (resolve_expr(S, e->u.cond.else_expr) != 0) {
                scope_pop(S);
                return -1;
            }
            scope_pop(S);
            return 0;
        case AST_EX_INCDEC:
            return resolve_expr(S, e->u.incdec.operand);
        case AST_EX_CALL:
            if (getenv("CSGC_DEBUG_NAME"))
                fprintf(stderr,
                        "DEBUG_CALL line=%d recv=%p rkind=%d rname=%s rfield=%d owner=%s pkg=%s\n",
                        e->line, (void *)e->u.call.receiver,
                        e->u.call.receiver ? (int)e->u.call.receiver->kind : -1,
                        (e->u.call.receiver &&
                         e->u.call.receiver->kind == AST_EX_NAME &&
                         e->u.call.receiver->u.name.name)
                            ? e->u.call.receiver->u.name.name
                            : "-",
                        e->u.call.receiver && e->u.call.receiver->kind == AST_EX_NAME
                            ? e->u.call.receiver->u.name.is_field
                            : -1,
                        e->u.call.owner ? e->u.call.owner : "-",
                        (S->program && S->program->pkg) ? S->program->pkg : "-");
            if (e->u.call.receiver) {
                int unit = try_unit_static_call(S, e);
                if (unit < 0) return -1;
                if (!unit) {
                    int ext = try_external_static_call(S, e);
                    if (ext < 0) return -1;
                }
            } else if (!e->u.call.owner) {
                /* 鏃犻檺瀹氬悕璋冪敤鍙兘闈犻殣寮?this锛涗繚瀹堝湴璁颁笅 this 鎹曡幏 */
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
            /* 褰㈠弬鍏堜互璇硶绫诲瀷鍏ユ爤锛堟湭鍐欑被鍨嬩负 VOID锛宼ypecheck 鏃舵寜 SAM 琛ュ叏锛夛紱
               base_count 鐢ㄦ潵鍒ゆ柇 body 閲屽摢浜涘悕瀛楁潵鑷鍥淬€?*/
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
            /* 瑁稿悕瀛楀厛鎸夌被鍨嬪鐞嗭紱鑻ュ畠鏄眬閮?瀛楁/this锛屽垯鏀瑰啓鎴愭帴鏀惰€呰〃杈惧紡 */
            if (e->u.method_ref.is_type && e->u.method_ref.type_name) {
                const char *name = e->u.method_ref.type_name;
                int is_value = strcmp(name, "this") == 0 ||
                               strcmp(name, "super") == 0;
                if (!is_value) {
                    if (locals_find(&S->locals, name) >= 0) {
                        is_value = 1;
                    } else {
                        FieldRef fr;
                        if (field_lookup(S, S->cls->name, name, &fr))
                            is_value = 1;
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
                AstExpr *rq = e->u.method_ref.receiver;
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr, "DEBUG_MREF line=%d recv_kind=%d is_type=%d type_name=%s\n",
                            e->line, (int)rq->kind, e->u.method_ref.is_type,
                            e->u.method_ref.type_name ? e->u.method_ref.type_name : "-");
                if (rq->kind == AST_EX_FIELD || rq->kind == AST_EX_NAME) {
                    char *qcls = resolve_type_qualifier_chain(S, rq);
                    if (qcls) {
                        free(e->u.method_ref.type_name);
                        e->u.method_ref.type_name = qcls;
                        e->u.method_ref.is_type = 1;
                        e->u.method_ref.receiver = NULL;
                        return 0;
                    }
                }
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
            /* 缁撴灉绫诲瀷涓?type_of 瀵归綈锛屼緵鍚庣画瀛楁/璋冪敤瑙ｆ瀽 */
            {
                int d = e->u.new_array.dims;
                switch (e->u.new_array.elem_type.kind) {
                    case AST_TY_BOOL:
                        e->ty = ast_ty_builtin(d >= 3 ? AST_TY_BOOL_ARRAY3
                                                      : (d >= 2 ? AST_TY_BOOL_ARRAY2
                                                                : AST_TY_BOOL_ARRAY));
                        break;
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

/* 妯″紡 instanceof锛氭敹闆嗘潯浠朵负鐪?鍋囨椂蹇呭畾缁戝畾鐨勬ā寮忓彉閲忓苟鐧昏鍒板綋鍓嶄綔鐢ㄥ煙銆?*/
static int declare_pattern_local(Sema *S, AstExpr *e) {
    if (!e || !e->u.typeop.pattern_name || !e->u.typeop.type_name) return 0;
    AstTypeRef t = ast_ty_from_binary(S, e->u.typeop.type_name);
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
            /* Type.NAME = v锛氶檺瀹氱被鍨嬪悕鍐欓潤鎬佸瓧娈?*/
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
            /* 浣嶇疆鍚堟硶鎬у凡鐢?normalize_ctors 淇濊瘉锛涜繖閲屽彧鎷︺€岄潪鏋勯€犲櫒閲屽啓
               super(...)/this(...)銆嶈繖绉嶈娉曚笂鍚堟硶銆佽涔変笂闈炴硶鐨勭敤娉?*/
            if (!S->method || !S->method->is_ctor) {
                fail_at(S, s->line, s->col,
                        s->is_super
                            ? "call to super must be first statement in constructor"
                            : "call to this must be first statement in constructor");
                return -1;
            }
            /* 非 static 成员内部类的构造器有一个隐式首参 this$0；
               this(...) 转发到同类重载构造器时补传当前外层实例。 */
            if (!s->is_super && S->cls && S->cls->outer_name &&
                !S->cls->is_local && !S->cls->is_static_nested &&
                !S->cls->is_interface &&
                (!S->cls->is_anonymous || S->cls->has_outer_this)) {
                AstExpr *outer = ast_alloc_expr();
                if (!outer) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                outer->kind = AST_EX_NAME;
                outer->line = s->line;
                outer->col = s->col;
                outer->u.name.name = dup_text("this$0");
                if (!outer->u.name.name) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                int n = s->arg_count;
                AstExpr **na = realloc(s->args, (size_t)(n + 1) * sizeof(*na));
                if (!na) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                s->args = na;
                memmove(&na[1], &na[0], (size_t)n * sizeof(*na));
                na[0] = outer;
                s->arg_count = n + 1;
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
            /* 枚举 switch 的无限定标签需要在 resolve 阶段知道选择器是枚举类型；
               方法调用等表达式此时尚未做类型推导，先补一次 type_of。 */
            if (s->expr && !is_int_type(s->expr->ty) &&
                !(s->expr->ty.kind == AST_TY_OBJECT && s->expr->ty.cls &&
                  is_enum_class_name(S, s->expr->ty.cls))) {
                type_of(S, s->expr);
                if (S->failed) return -1;
            }
            S->switch_depth++;
            for (int i = 0; i < s->case_count; i++) {
                for (int k = 0; k < s->cases[i].label_count; k++) {
                    AstExpr *lab = (s->cases[i].labels && s->cases[i].labels[k])
                                       ? s->cases[i].labels[k] : NULL;
                    int pre_resolved = 0;
                    if (lab && lab->kind == AST_EX_NAME && lab->u.name.name &&
                        s->expr && s->expr->ty.kind == AST_TY_OBJECT &&
                        s->expr->ty.cls &&
                        is_enum_class_name(S, s->expr->ty.cls) &&
                        locals_find(&S->locals, lab->u.name.name) < 0) {
                        FieldRef efr;
                        if (field_lookup(S, s->expr->ty.cls, lab->u.name.name, &efr)) {
                            lab->u.name.is_field = 1;
                            lab->u.name.owner = dup_text(efr.owner->name);
                            lab->ty = efr.field->type;
                        } else {
                            lab->u.name.is_field = 1;
                            lab->u.name.owner = dup_text(s->expr->ty.cls);
                            lab->ty = ast_ty_object(s->expr->ty.cls);
                        }
                        pre_resolved = 1;
                    }
                    if (lab && !pre_resolved && resolve_expr(S, lab) != 0) {
                        S->switch_depth--;
                        return -1;
                    }
                }
                if ((!s->cases[i].labels || s->cases[i].label_count == 0) &&
                    s->cases[i].label) {
                    AstExpr *lab = s->cases[i].label;
                    int pre_resolved = 0;
                    if (lab->kind == AST_EX_NAME && lab->u.name.name &&
                        s->expr && s->expr->ty.kind == AST_TY_OBJECT &&
                        s->expr->ty.cls &&
                        is_enum_class_name(S, s->expr->ty.cls) &&
                        locals_find(&S->locals, lab->u.name.name) < 0) {
                        FieldRef efr;
                        if (field_lookup(S, s->expr->ty.cls, lab->u.name.name, &efr)) {
                            lab->u.name.is_field = 1;
                            lab->u.name.owner = dup_text(efr.owner->name);
                            lab->ty = efr.field->type;
                        } else {
                            lab->u.name.is_field = 1;
                            lab->u.name.owner = dup_text(s->expr->ty.cls);
                            lab->ty = ast_ty_object(s->expr->ty.cls);
                        }
                        pre_resolved = 1;
                    }
                    if (!pre_resolved && resolve_expr(S, lab) != 0) {
                        S->switch_depth--;
                        return -1;
                    }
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
            /* 绫讳綋宸茬敱 parser 鎻愬崌涓虹嫭绔?AstClass 骞惰繘鍏ョ紪璇戝崟鍏冪被琛紝
               杩欓噷鍙槸澹版槑浣嶇疆鐨勫崰浣嶈鍙ワ紝杩愯鏈熸棤鍔ㄤ綔銆?*/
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
                /* 某分支必定以 return/break/continue 结束：另一分支的条件
                   模式变量在 if 之后的语句里继续可见（JLS 6.3.2 流作用域）。 */
                if (block_always_abrupt(&s->else_block) &&
                    declare_true_patterns(S, s->expr) != 0)
                    return -1;
                if (block_always_abrupt(&s->then_block) &&
                    declare_false_patterns(S, s->expr) != 0)
                    return -1;
            } else if (block_always_abrupt(&s->then_block)) {
                if (declare_false_patterns(S, s->expr) != 0) return -1;
            }
            return 0;
        }
        case AST_ST_WHILE: {
            if (resolve_expr(S, s->expr) != 0) return -1;
            int w_mark = S->locals.count;
            if (scope_push(S, w_mark) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (declare_true_patterns(S, s->expr) != 0) {
                scope_pop(S);
                return -1;
            }
            S->loop_depth++;
            int rc = resolve_block(S, &s->then_block, 1);
            S->loop_depth--;
            scope_pop(S);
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
    /* 瀛楁鍒濆€煎湪鏃?locals 鐜涓嬭В鏋?*/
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
    for (int i = 0; i < cl->static_block_count; i++) {
        locals_reset(S);
        S->method = NULL;
        S->in_instance_field_init = 0;
        if (resolve_block(S, &cl->static_blocks[i].block, 1) != 0) return -1;
    }
    for (int i = 0; i < cl->instance_block_count; i++) {
        locals_reset(S);
        S->method = NULL;
        S->in_instance_field_init = 1;
        int r = resolve_block(S, &cl->instance_blocks[i].block, 1);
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

/* 鏉′欢瀹炲弬鍦ㄩ噸杞芥煡鎵惧墠鍙В鏋愭潯浠跺拰闈炴潯浠跺彾瀛愶紱宓屽鏉′欢鍚屾牱淇濈暀 VOID锛?   绛夊灞傚€欓€夊舰鍙傜‘瀹氬悗鐢?type_of_expected 閫掑綊涓嬩紶鐩爣绫诲瀷銆?*/
static int prepare_cond_arg_types(Sema *S, AstExpr *cond) {
    if (!cond || cond->kind != AST_EX_COND) return -1;

    type_of(S, cond->u.cond.cond);
    if (S->failed) return -1;

    int cond_mark = S->locals.count;
    for (int i = 0; i < 2; i++) {
        AstExpr *branch = i == 0 ? cond->u.cond.then_expr : cond->u.cond.else_expr;
        if (!branch) return -1;
        if (scope_push(S, cond_mark) != 0) return -1;
        int prc = (i == 0) ? declare_true_patterns(S, cond->u.cond.cond)
                           : declare_false_patterns(S, cond->u.cond.cond);
        if (prc != 0) { scope_pop(S); return -1; }
        if (is_poly_expr(branch)) {
            branch->ty = ast_ty_builtin(AST_TY_VOID);
        } else if (branch->kind == AST_EX_COND) {
            prc = prepare_cond_arg_types(S, branch);
        } else {
            type_of(S, branch);
            prc = S->failed ? -1 : 0;
        }
        scope_pop(S);
        if (prc != 0) return -1;
    }

    /* 鏁翠釜鏉′欢琛ㄨ揪寮忕殑 lub 绛夊€欓€夊舰鍙傜‘瀹氬悗鍐嶅悎骞躲€?*/
    cond->ty = ast_ty_builtin(AST_TY_VOID);
    return 0;
}

/* 璋冪敤/鏋勯€犲櫒瀹炲弬鍦ㄩ噸杞芥煡鎵惧墠鐨勭被鍨嬫敹闆嗐€傛櫘閫氳〃杈惧紡寰楀埌鐙珛绫诲瀷锛沴ambda銆?   鏂规硶寮曠敤鍜岄《灞傛潯浠惰〃杈惧紡淇濈暀 VOID锛岀瓑鍊欓€夋柟娉曞舰鍙傜‘瀹氬悗鍋氱洰鏍囨帹鏂€?*/
static int call_has_poly_arg(const AstExpr *e) {
    if (!e || e->kind != AST_EX_CALL) return 0;
    for (int i = 0; i < e->u.call.arg_count; i++) {
        AstExpr *a = e->u.call.args[i];
        if (!a) continue;
        if (a->kind == AST_EX_LAMBDA) return 1;
        if (a->kind == AST_EX_CALL && call_has_poly_arg(a)) return 1;
    }
    return 0;
}

static int desc_param_count(const char *d) {
    if (!d || *d != '(') return -1;
    int n = 0;
    const char *p = d + 1;
    while (*p && *p != ')') {
        while (*p == '[') p++;
        if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
        else if (*p) p++;
        n++;
    }
    return n;
}

/* 无目标类型时先为带 lambda/方法引用实参的外部泛型调用选一个候选并记下
   描述符（invoke_kind 保持 0 作为待定标记），等外层调用给出形参目标后
   再由 retype_external_call_with_expected 正式定型。 */
static int provisional_external_call(Sema *S, AstExpr *a) {
    if (!S || !a || a->kind != AST_EX_CALL) return 0;
    if (a->u.call.receiver || !a->u.call.owner || !a->u.call.name) return 0;
    if (class_index(S, a->u.call.owner) >= 0) return 0;
    if (!call_has_poly_arg(a)) return 0;
    /* Symtab 缓存：外部 owner 类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(a->u.call.owner, S->classpath);
    if (!cf) return 0;
    char desc[512];
    int matches = 0, flags_match = 0;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *cand = &cf->methods[i];
        const char *mn = cf_utf8(cf, cand->name_index);
        const char *ds = cf_utf8(cf, cand->desc_index);
        if (mn && ds && strcmp(mn, a->u.call.name) == 0 &&
            desc_param_count(ds) == a->u.call.arg_count) {
            matches++;
            if (strlen(ds) < sizeof(desc)) {
                strcpy(desc, ds);
                flags_match = cand->access_flags;
            }
        }
    }
    if (matches != 1) return 0;
    free(a->u.call.desc);
    a->u.call.desc = dup_text(desc);
    if (!a->u.call.desc) return 0;
    free(a->u.call.decl_owner);
    a->u.call.decl_owner = dup_text(a->u.call.owner);
    a->u.call.varargs_pack_from = -1;
    a->u.call.invoke_kind = 0;
    const char *rp = strchr(desc, ')');
    if (rp && rp[1] == 'L') {
        const char *semi = strchr(rp + 2, ';');
        if (semi) {
            char rb[256];
            size_t rl = (size_t)(semi - (rp + 2));
            if (rl >= sizeof(rb)) rl = sizeof(rb) - 1;
            memcpy(rb, rp + 2, rl);
            rb[rl] = 0;
            a->ty = ast_ty_object(sema_intern(S, rb));
        } else a->ty = ast_ty_builtin(AST_TY_OBJECT);
    } else if (rp && rp[1] == '[') {
        char rb[256];
        size_t rl = strlen(rp + 1);
        if (rl >= sizeof(rb)) rl = sizeof(rb) - 1;
        memcpy(rb, rp + 1, rl);
        rb[rl] = 0;
        a->ty = ast_ty_from_binary(S, rb);
    } else {
        a->ty = ast_ty_builtin((rp && rp[1] == 'V') ? AST_TY_VOID : AST_TY_OBJECT);
    }
    (void)flags_match;
    return 1;
}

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
        /* 带 lambda 实参的链式外部调用（如 stream().collect(LinkedHashMap::new,
           (r,e)->r.put(...), ...)）在无目标类型时可能因类型变量暂擦为 Object
           而在 lambda 体内失败；保留 desc 为空，交给外层实参目标类型重推。 */
        if (args[i]->kind == AST_EX_CALL && args[i]->u.call.receiver &&
            call_has_poly_arg(args[i])) {
            sema_trial_suppress++;
            type_of(S, args[i]);
            sema_trial_suppress--;
            if (S->failed) {
                S->failed = 0;
                free(args[i]->u.call.desc);
                args[i]->u.call.desc = NULL;
                free(args[i]->u.call.decl_owner);
                args[i]->u.call.decl_owner = NULL;
                args[i]->u.call.invoke_kind = 0;
                args[i]->ty = ast_ty_builtin(AST_TY_VOID);
                continue;
            }
            if (!args[i]->u.call.desc) {
                args[i]->ty = ast_ty_builtin(AST_TY_VOID);
                continue;
            }
            continue;
        }
        if (provisional_external_call(S, args[i])) continue;
        type_of(S, args[i]);
        if (S->failed) return -1;
    }
    return 0;
}

/* 鏂规硶璁块棶妫€鏌ワ細閿欒淇℃伅閲屽甫 javac 閭ｆ牱鐨勬嫭鍙凤紙'm()' has private access in A锛?*/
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
    if (retarget_call_args(S, args, arg_count, callee) != 0) return -1;
    if (callee && callee->param_count == arg_count) {
        for (int i = 0; i < arg_count; i++) {
            if (!args[i] || is_poly_expr(args[i])) continue;
            AstTypeRef want = callee->params[i].type;
            int is_null = args[i]->ty.kind == AST_TY_OBJECT && !args[i]->ty.cls;
            int is_tvar = args[i]->ty.sig && args[i]->ty.sig[0] == 'T' &&
                          args[i]->ty.sig[1] &&
                          args[i]->ty.sig[strlen(args[i]->ty.sig) - 1] == ';';
            int is_wild_arg = args[i]->ty.sig &&
                              (strchr(args[i]->ty.sig, '*') ||
                               strchr(args[i]->ty.sig, '+') ||
                               strchr(args[i]->ty.sig, '-'));
            if ((want.wildcard_write_denied || want.capture_variance) &&
                want.capture_variance != '*' &&
                !is_null && !is_tvar && !is_wild_arg) {
                if (getenv("CSGC_DEBUG_ARGS"))
                    fprintf(stderr, "CAPTURE_REJECT line=%d col=%d want(k=%d cls=%s sig=%s cv=%c wwd=%d) arg(k=%d cls=%s sig=%s)\n",
                            args[i]->line, args[i]->col, (int)want.kind,
                            want.cls ? want.cls : "-", want.sig ? want.sig : "-",
                            want.capture_variance ? want.capture_variance : '0',
                            want.wildcard_write_denied, (int)args[i]->ty.kind,
                            args[i]->ty.cls ? args[i]->ty.cls : "-",
                            args[i]->ty.sig ? args[i]->ty.sig : "-");
                fail_at(S, args[i]->line, args[i]->col,
                        "wildcard-parameterized parameter");
                return -1;
            }
        }
    }
    /* 澶氭€佸疄鍙傦紙lambda / 鏂规硶寮曠敤锛夋鏃舵墠鎷垮埌鐩爣绫诲瀷 */
    if (callee && callee->param_count == arg_count) {
        for (int i = 0; i < arg_count; i++) {
            if (is_poly_expr(args[i]) || is_deferred_cond_arg(args[i])) {
                AstTypeRef wt = callee->params[i].type;
                if (callee->is_varargs && i == callee->param_count - 1 &&
                    callee->param_count >= 1) {
                    AstTypeRef elem =
                        ast_ty_element(callee->params[i].type);
                    if (elem.kind != AST_TY_VOID &&
                        (!args[i] || !ast_ty_is_array(args[i]->ty)))
                        wt = elem;
                }
                type_of_expected(S, args[i], wt);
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
        if (getenv("CSGC_DEBUG_ARGS")) {
            fprintf(stderr, "VARARGS-MISMATCH line=%d col=%d callee=%s pc=%d ac=%d\n",
                    line, col, callee->name ? callee->name : "?", callee->param_count, arg_count);
            for (int i = 0; i < callee->param_count; i++) {
                const AstTypeRef *t = &callee->params[i].type;
                fprintf(stderr, "  P[%d] k=%d cls=%s sig=%s\n", i, (int)t->kind,
                        t->cls ? t->cls : "-", t->sig ? t->sig : "-");
            }
            for (int i = 0; i < arg_count; i++) {
                const AstTypeRef *t = args[i] ? &args[i]->ty : NULL;
                fprintf(stderr, "  A[%d] k=%d cls=%s sig=%s\n", i,
                        t ? (int)t->kind : -1, t && t->cls ? t->cls : "-",
                        t && t->sig ? t->sig : "-");
            }
        }
        fail_at(S, line, col, "argument type mismatch");
        return -1;
    }
    if (callee->param_count != arg_count) {
        fail_at(S, line, col, "wrong number of arguments");
        return -1;
    }
    if (getenv("CSGC_DEBUG_ARGS")) {
        fprintf(stderr, "DEBUG_ARGS line=%d col=%d callee=%s pc=%d ac=%d\n",
                line, col, callee->name ? callee->name : "?", callee->param_count,
                arg_count);
        for (int i = 0; i < callee->param_count; i++) {
            char db[128];
            const AstTypeRef *t = &callee->params[i].type;
            fprintf(stderr, "  P[%d] kind=%d cls=%s sig=%s desc=%s\n", i, t->kind,
                    t->cls ? t->cls : "(null)", t->sig ? t->sig : "(null)",
                    ty_desc(*t, db, sizeof(db)) ? db : "?");
        }
        for (int i = 0; i < arg_count; i++) {
            char db[128];
            const AstTypeRef *t = args[i] ? &args[i]->ty : NULL;
            fprintf(stderr, "  A[%d] kind=%d cls=%s sig=%s desc=%s\n", i,
                    t ? (int)t->kind : -1, t && t->cls ? t->cls : "(null)",
                    t && t->sig ? t->sig : "(null)",
                    t && ty_desc(*t, db, sizeof(db)) ? db : "?");
        }
    }
    fail_at(S, line, col, "argument type mismatch");
    return -1;
}

static int check_call_args(Sema *S, AstExpr *call, const AstMethod *callee) {
    return check_args_against(S, call->u.call.args, call->u.call.arg_count,
                              callee, call->line, call->col);
}

/* 娌挎湰鍦?super 閾炬壘鍒拌法鍒?classpath/Bootstrap 鐨勭涓€涓閮ㄧ埗绫汇€?   ClassInfo.super 鍦ㄥ閮ㄧ埗绫昏竟鐣屼笂娌℃湁鏈湴涓嬫爣銆?*/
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
        /* 鏈樉寮忓啓 extends 鐨勭被/鎺ュ彛锛岀户鎵块摼鏍规槸 java.lang.Object銆?*/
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

/* 鏀堕泦鏈湴绫荤户鎵块摼涓婄洿鎺?implements 鐨勫閮ㄦ帴鍙ｏ紱澶栭儴鐖剁被鑷韩鐨勬帴鍙ｇ敱
   external_lookup_walk 娌垮閮?super 閾捐嚜琛屽睍寮€銆?*/
static int local_collect_external_ifaces(Sema *S, const char *cls_name,
                                         char ***out, int *count) {
    *out = NULL;
    *count = 0;
    int cap = 0;
    int ci = class_index(S, cls_name);
    int guard = 0;
    char **pending = NULL;
    int pn = 0, pcap = 0;

    for (int c = ci; c >= 0 && guard++ <= S->class_count;
         c = S->classes[c].super) {
        const AstClass *k = S->classes[c].decl;
        if (!k) break;
        for (int j = 0; j < k->iface_count; j++) {
            const char *iname = k->ifaces[j];
            if (!iname) continue;
            if (class_index(S, iname) >= 0) {
                /* 本地超接口（如 NamedContributors -> Iterable）：
                   继续沿其接口图收集它继承的外部接口。 */
                if (!binary_name_list_contains(pending, pn, iname)) {
                    if (pn >= pcap) {
                        int npc = pcap ? pcap * 2 : 4;
                        char **nx = realloc(pending, (size_t)npc * sizeof(*nx));
                        if (!nx) { free(pending); return -1; }
                        pending = nx; pcap = npc;
                    }
                    pending[pn++] = dup_text(iname);
                }
                continue;
            }
            if (binary_name_list_contains(*out, *count, iname)) continue;

            if (*count >= cap) {
                int ncap = cap ? cap * 2 : 4;
                char **next = realloc(*out, (size_t)ncap * sizeof(*next));
                if (!next) {
                    for (int i = 0; i < *count; i++) free((*out)[i]);
                    free(*out);
                    *out = NULL;
                    *count = 0;
                    free(pending);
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
                free(pending);
                return -1;
            }
            (*count)++;
        }
    }
    for (int pi = 0; pi < pn; pi++) {
        int ici = class_index(S, pending[pi]);
        if (ici < 0) continue;
        const AstClass *k = S->classes[ici].decl;
        if (!k) continue;
        for (int j = 0; j < k->iface_count; j++) {
            const char *iname = k->ifaces[j];
            if (!iname) continue;
            if (class_index(S, iname) >= 0) {
                if (!binary_name_list_contains(pending, pn, iname)) {
                    if (pn >= pcap) {
                        int npc = pcap ? pcap * 2 : 4;
                        char **nx = realloc(pending, (size_t)npc * sizeof(*nx));
                        if (!nx) { free(pending); return -1; }
                        pending = nx; pcap = npc;
                    }
                    pending[pn++] = dup_text(iname);
                }
                continue;
            }
            if (binary_name_list_contains(*out, *count, iname)) continue;
            if (*count >= cap) {
                int ncap = cap ? cap * 2 : 4;
                char **next = realloc(*out, (size_t)ncap * sizeof(*next));
                if (!next) {
                    for (int i = 0; i < *count; i++) free((*out)[i]);
                    free(*out);
                    *out = NULL;
                    *count = 0;
                    free(pending);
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
                free(pending);
                return -1;
            }
            (*count)++;
        }
    }
    for (int i = 0; i < pn; i++) free(pending[i]);
    free(pending);
    return 0;
}

/* 鏈湴 AST 鏂规硶鏌ユ壘澶辫触鍚庯紝浠庡閮ㄧ埗绫婚摼鎴栧閮ㄦ帴鍙ｉ粯璁ゆ柟娉曡В鏋愮户鎵胯皟鐢ㄣ€?   杩斿洖 1锛氬懡涓苟宸插洖濉?call锛?锛氭病鏈夐€傜敤鏂规硶锛?1锛氬凡浜х敓璇箟璇婃柇銆?*/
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

    /* 鎺ュ彛 static 鏂规硶涓嶈瀹炵幇绫荤户鎵匡紝涓嶈兘閫氳繃绠€鍗曟柟娉曞悕/this 璋冪敤銆?*/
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
        /* 鏄惧紡鎺ユ敹鑰咃紙濡?obj.m()锛変笉渚濊禆褰撳墠瀹炰緥涓婁笅鏂囷紱鍙湁闅愬紡 this 璋冪敤
           鎵嶈姹傚綋鍓嶆柟娉曟湰韬槸瀹炰緥鏂规硶銆?*/
        if (implicit_this && (!S->method || S->method->is_static) &&
            !S->in_instance_field_init) {
            external_method_hit_free(&hit);
            fail_at(S, e->line, e->col, "instance method call from static context");
            return -1;
        }
        if (implicit_this) {
            if (getenv("CSGC_DEBUG_NAME"))
                fprintf(stderr, "SYNTH_THIS1 cls=%s method=%s call=%s line=%d\n",
                        S->cls && S->cls->name ? S->cls->name : "?",
                        S->method && S->method->name ? S->method->name : "?",
                        e->u.call.name ? e->u.call.name : "?", e->line);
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
    /* 以接收者静态类型作为泛型视图：本地类需沿其 super_args/iface_args
       映射到外部父类/接口，否则父类类型变量会退化为擦除 Object。 */
    const char *view_owner = (ref_owner && ref_owner[0]) ? ref_owner
                                                         : lookup_owner;
    ext_generic_apply_method(S, &hit, view_owner, recv_sig,
                             e->u.call.args, e->u.call.arg_count, &tmp);
    if (check_call_args(S, e, &tmp) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    /* 泛型 throws（如 Optional.orElseThrow 的 throws X）要等 lambda
       反向推断出 X 之后，才能判断是否仍是受检异常。 */
    ext_generic_infer_poly_returns(S, &hit, view_owner, recv_sig,
                                   e->u.call.args, e->u.call.arg_count, &tmp);
    if (check_checked_exception_names(S, hit.throws_names, hit.throws_count,
                                      e->line, e->col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    call_set_varargs_pack(S, e, &tmp);
    e->ty = tmp.return_type;
    free(tmp.params);

    const char *owner = invoke_special ? hit.decl_owner
                                       : (ref_owner ? ref_owner : hit.decl_owner);
    char *owner_copy = dup_text(owner);
    char *acc_name = NULL;
    char *acc_host = NULL;
    const char *acc_h = protected_accessor_host(S, hit.access, hit.decl_owner);
    if (acc_h) {
        const char *req = sema_request_accessor(
            S, acc_h, e->u.call.name, hit.desc, hit.is_static,
            e->line, e->col);
        if (req) {
            acc_name = dup_text(req);
            acc_host = dup_text(acc_h);
        }
    }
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
        /* 鏈湴瀛愮被浣滀负 Methodref 鐨勯潤鎬?owner锛汮VM 瑙ｆ瀽鏃朵細缁х画杩涘叆澶栭儴鐖剁被銆?*/
        e->u.call.invoke_kind = AST_CALL_VIRTUAL;
        e->u.call.owner_iface = 0;
    }
    if (acc_name && acc_host) {
        free(e->u.call.name);
        e->u.call.name = acc_name;
        free(e->u.call.decl_owner);
        e->u.call.decl_owner = acc_host;
        e->u.call.invoke_kind = is_static ? AST_CALL_STATIC : AST_CALL_VIRTUAL;
        e->u.call.owner_iface = 0;
        e->u.call.synthetic = 1;
    } else {
        free(acc_name);
        free(acc_host);
    }
    return 1;
}

/* 绫荤埗閾句紭鍏堜簬鎺ュ彛榛樿鏂规硶锛泂uper.m() 鍙煡鐩存帴澶栭儴鐖剁被銆?*/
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

/* I.super.m(...)锛氭樉寮忚皟鐢ㄧ洿鎺ョ埗鎺ュ彛 I 鐨勶紙榛樿锛夋柟娉曘€?   JLS 15.12.1 瑕佹眰 I 鏄綋鍓嶇被鐨勭洿鎺ヨ秴鎺ュ彛锛屽苟涓斿彧鑳藉嚭鐜板湪瀹炰緥涓婁笅鏂囬噷锛?   璇箟涓婃槸**闈炶櫄**璋冪敤鈥斺€旇繖姝ｆ槸 JVM 鎶?invokespecial 涔熺暀缁欐帴鍙ｆ柟娉曠殑鍘熷洜
   锛圝VMS 6.5锛欼nterfaceMethodref 褰㈠紡鐨?invokespecial锛夈€?*/
static AstTypeRef resolve_iface_super_call(Sema *S, AstExpr *e) {
    AstExpr *recv = e->u.call.receiver;
    const char *raw_name = recv->u.iface_super;
    if (getenv("CSGC_DEBUG_ARGS"))
        fprintf(stderr, "[IFACE-SUPER-CALL] raw=%s method=%s\n",
                raw_name ? raw_name : "-", e->u.call.name ? e->u.call.name : "-");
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
        /* 鎶借薄鏂规硶涓嶈兘杩欐牱璁块棶锛欼.super 鍙兘鐢ㄦ潵銆屽€熺敤銆嶉粯璁ゅ疄鐜?*/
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
        /* JVMS 4.4.2锛氶檺瀹氱被鍨嬪氨鏄啓鍦ㄦ簮鐮侀噷鐨?I锛岃€屼笉鏄湡姝ｅ０鏄庤鏂规硶鐨勬帴鍙?*/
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
    /* 泛型 throws 要等 lambda 反向推断完成后再检查。 */
    ext_generic_infer_poly_returns(S, &hit, iname, NULL,
                                   e->u.call.args, e->u.call.arg_count, &tmp);
    if (check_checked_exception_names(S, hit.throws_names, hit.throws_count,
                                      e->line, e->col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        free(iname);
        return ast_ty_builtin(AST_TY_VOID);
    }
    call_set_varargs_pack(S, e, &tmp);
    e->ty = tmp.return_type;
    free(tmp.params);

    e->u.call.decl_owner = iname;
    e->u.call.desc = hit.desc;
    hit.desc = NULL;
    external_method_hit_free(&hit);
    /* 澶栭儴鐖舵帴鍙ｉ粯璁ゆ柟娉曞悓鏍风敓鎴?InterfaceMethodref 褰㈠紡鐨?invokespecial銆?*/
    e->u.call.invoke_kind = AST_CALL_SPECIAL;
    e->u.call.owner_iface = 1;
    return e->ty;
}

static int typecheck_stmt(Sema *S, AstStmt *s);
static int typecheck_block(Sema *S, AstBlock *b, int push_scope);
static int block_always_returns(const AstBlock *b);
static int block_always_abrupt(const AstBlock *b);
static AstTypeRef type_of(Sema *S, AstExpr *e);
static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

/* 鍚屼竴涓鍚嶏紙鍚嶅瓧 + 鍙傛暟琛級鍦ㄦ帴鍙ｅ浘閲屽彧绠椾竴涓娊璞℃柟娉?*/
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

/* Object 鐨?public 鏂规硶涓嶇畻鍑芥暟寮忔帴鍙ｇ殑鎶借薄鏂规硶锛圝LS 9.8锛?*/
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

/* 鎵惧埌鐩爣鍑芥暟寮忔帴鍙ｇ殑鍞竴鎶借薄鏂规硶锛涘け璐ユ椂宸叉姤閿欍€?*/
static const AstMethod *sam_find_external_super(Sema *S, int ci, AstExpr *at);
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
        if (n == 0) {
            const AstMethod *ext_sam = sam_find_external_super(S, ci, at);
            if (ext_sam) return ext_sam;
            if (S->failed) return NULL;
        }
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "not a functional interface: %d abstract methods", n);
        fail_at(S, at->line, at->col, msg);
        return NULL;
    }
    return cands[0];
}

/* 把本地泛型函数式接口的实参替换进 SAM 参数/返回类型（用于 lambda / 方法引用）。 */
static const AstMethod *sam_find_subst(Sema *S, AstTypeRef iface, AstExpr *at,
                                       AstMethod *tmp, AstParam *storage,
                                       int cap) {
    const AstMethod *sam = sam_find(S, iface, at);
    if (!sam || !iface.cls || !iface.sig || !iface.sig[0]) return sam;
    int ci = class_index(S, iface.cls);
    if (ci < 0 || !S->classes[ci].decl) return sam;
    const AstClass *decl = S->classes[ci].decl;
    SemTypeVar ivars[64];
    int in = sema_collect_class_vars(S, decl, ivars, 64);
    if (in <= 0) return sam;
    char raw[256];
    const char *args = NULL, *args_end = NULL;
    if (!generic_sig_class_parts(iface.sig, raw, sizeof(raw),
                                 &args, &args_end, NULL) ||
        !args || !args_end || args == args_end)
        return sam;
    ExtTypeMap map;
    memset(&map, 0, sizeof(map));
    const char *p = args;
    for (int i = 0; i < in && p < args_end; i++) {
        if (*p == '+' || *p == '-') p++;
        AstTypeRef actual;
        const char *nxt = NULL;
        if (!generic_sig_parse_type(S, p, NULL, NULL, &actual, &nxt)) break;
        ext_map_put(S, &map, ivars[i].name, actual, 1);
        p = nxt;
    }
    if (map.count == 0 || sam->param_count > cap) return sam;
    *tmp = *sam;
    if (!tmp->erased_desc) {
        char *raw_desc = build_ast_descriptor(S, sam);
        if (raw_desc) {
            tmp->erased_desc = sema_intern(S, raw_desc);
            free(raw_desc);
        }
    }
    tmp->params = storage;
    for (int k = 0; k < sam->param_count; k++) {
        storage[k] = sam->params[k];
        AstTypeRef pt = sam->params[k].type;
        if (pt.sig && pt.sig[0]) {
            AstTypeRef sub;
            if (generic_sig_parse_type(S, pt.sig, &map, NULL, &sub, NULL))
                storage[k].type = sub;
        }
    }
    AstTypeRef rt = sam->return_type;
    if (rt.sig && rt.sig[0]) {
        AstTypeRef sub;
        if (generic_sig_parse_type(S, rt.sig, &map, NULL, &sub, NULL))
            tmp->return_type = sub;
    }
    return tmp;
}

/* 澶栭儴娉涘瀷鍑芥暟寮忔帴鍙ｇ殑 SAM 瑙ｆ瀽缁撴灉銆俻arams 鐢?external_desc_to_ast_method
   鍒嗛厤锛沨it 鎸佹湁 Signature / 澹版槑绫荤瓑瀛楃涓层€?*/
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

/* 浠?classpath 鎺ュ彛璇诲彇鍞竴鎶借薄鏂规硶锛屽苟鎸?expected 鐨勬硾鍨嬪疄鍙?鎹曡幏鍙樺寲缁嗗寲銆?   瀛楄妭鐮佹弿杩扮濮嬬粓淇濈暀澶栭儴绫绘枃浠朵腑鐨勬摝闄ゅ舰寮忋€?*/
static int ext_sam_load(Sema *S, AstTypeRef expected, AstExpr *at,
                        ExtSam *out) {
    memset(out, 0, sizeof(*out));
    if (expected.kind != AST_TY_OBJECT || !expected.cls) {
        if (getenv("CSGC_DEBUG_ARGS"))
            fprintf(stderr, "SAMS_LOAD_FAIL kind=%d cls=%s argkind=%d name=%s\n",
                    (int)expected.kind, expected.cls ? expected.cls : "-",
                    at ? (int)at->kind : -1,
                    at && at->u.method_ref.name ? at->u.method_ref.name : "-");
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

    const ClassFile *cf = symtab_external_cf(reqs[chosen].owner, S->classpath);
    if (!cf) {
        fail_at(S, at->line, at->col, "functional interface class is unavailable");
        goto fail;
    }

    const MethodInfo *mi = NULL;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const MethodInfo *candidate = &cf->methods[i];
        const char *mn = cf_utf8(cf, candidate->name_index);
        const char *ds = cf_utf8(cf, candidate->desc_index);
        if (mn && ds && strcmp(mn, reqs[chosen].name) == 0 &&
            strcmp(ds, reqs[chosen].desc) == 0) {
            mi = candidate;
            break;
        }
    }
    if (!mi) {
        fail_at(S, at->line, at->col, "functional interface method is unavailable");
        goto fail;
    }

    const char *sig = mi->signature_index
                          ? cf_utf8(cf, mi->signature_index)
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
        fail_at(S, at->line, at->col, "out of memory");
        goto fail;
    }
    out->method.name = dup_text(reqs[chosen].name);
    out->method.erased_desc = sema_intern(S, reqs[chosen].desc);
    if (!out->method.name || !out->method.erased_desc) {
        fail_at(S, at->line, at->col, "out of memory");
        goto fail;
    }
    if (mi->throws_count > 0) {
        out->hit.throws_names =
            calloc((size_t)mi->throws_count, sizeof(char *));
        if (out->hit.throws_names) {
            for (uint16_t ti = 0; ti < mi->throws_count; ti++) {
                const char *en = cf_cp_class_name_at(cf, mi->throws_types[ti]);
                out->hit.throws_names[ti] = en ? dup_text(en) : NULL;
            }
            out->hit.throws_count = mi->throws_count;
            out->method.throws_names = out->hit.throws_names;
            out->method.throws_count = out->hit.throws_count;
        }
    }
    out->loaded = 1;

    ext_generic_apply_method(S, &out->hit, expected.cls, expected.sig,
                             NULL, 0, &out->method);
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "[SAM-RET] expected=%s esig=%s hit=%s ret_kind=%d ret_cls=%s ret_sig=%s\n",
                expected.cls ? expected.cls : "-", expected.sig ? expected.sig : "-",
                out->hit.signature ? out->hit.signature : "-",
                (int)out->method.return_type.kind,
                out->method.return_type.cls ? out->method.return_type.cls : "-",
                out->method.return_type.sig ? out->method.return_type.sig : "-");

    /* Consumer<? super CAP> 鎴栧灞?Box<? super ...>.consume(Consumer<T>)
       涓殑鎹曡幏褰㈠弬锛屽湪 lambda 浣撳唴鍙兘鎸変笂鐣?Object 浣跨敤锛涙柟娉曞紩鐢ㄤ篃蹇呴』
       鎺ュ彈 Object 褰㈠弬鐨勫疄鐜般€俥xtends 鎹曡幏淇濈暀宸叉浛鎹㈠嚭鐨勪笂鐣岀被鍨嬨€?*/
    if (out->hit.signature && out->method.param_count > 0) {
        ExtTypeMap map;
        ext_generic_decl_map_with_sig(S, expected.cls, expected.sig,
                                      out->hit.decl_owner, &map);
        if (getenv("CSGC_DEBUG_NAME"))
            fprintf(stderr,
                    "EXT_SAM cls=%s sig=%s cv=%d cai=%d decl=%s hsig=%s mapn=%d v0=%s w=%c vt=%s vs=%s\n",
                    expected.cls ? expected.cls : "-",
                    expected.sig ? expected.sig : "-",
                    (int)expected.capture_variance, expected.capture_arg_index,
                    out->hit.decl_owner ? out->hit.decl_owner : "-",
                    out->hit.signature ? out->hit.signature : "-", map.count,
                    map.count > 0 ? map.items[0].name : "-",
                    map.count > 0 ? map.items[0].wildcard : '0',
                    map.count > 0 && map.items[0].type.cls ? map.items[0].type.cls : "-",
                    map.count > 0 && map.items[0].type.sig ? map.items[0].type.sig : "-");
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

            /* 通配符来自接收者类型实参的捕获（如 superStringBox() 上调用
               consumeNow 时 AGenericConsumer<CAP super String>）：SAM 形参是
               捕获变量，lambda 体内只能按上界 Object 使用，方法引用也必须
               接受 Object；直接写在目标类型上的 ? super X 则按 ground target
               type 取 X（JLS 9.9），不能一并降成 Object。 */
            int captured = v && expected.capture_arg_index >= 0 &&
                           (v - map.items) == expected.capture_arg_index;
            if (captured)
                out->method.params[i].type.capture_variance = variance;
            if (captured && (variance == '-' || variance == '*')) {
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

/* 重载选择阶段验证未绑定方法引用 Owner::m 的接收者类型与目标 SAM 首参兼容，
   避免 Predicate<TableFieldInfo> 这类擦除后同元的候选抢走 SFunction<T,?>。 */
static int poly_mref_unbound_ok(Sema *S, AstTypeRef dst, const AstExpr *arg) {
    int save_failed = S->failed;
    sema_trial_suppress++;
    ExtSam es;
    memset(&es, 0, sizeof(es));
    int rc = ext_sam_load(S, dst, (AstExpr *)(uintptr_t)arg, &es);
    sema_trial_suppress--;
    if (S->failed) {
        S->failed = save_failed;
        rc = -1;
    }
    if (rc != 0) return 0;
    AstTypeRef owner = ast_ty_object(arg->u.method_ref.type_name);
    int ok = es.method.param_count >= 1 &&
             mref_unbound_receiver_ok(S, owner, es.method.params[0].type);
    ext_sam_free(&es);
    return ok;
}

static const AstMethod *sam_find_external_super(Sema *S, int ci, AstExpr *at) {
    if (ci < 0 || ci >= S->class_count || !S->classes[ci].decl) return NULL;
    const AstClass *cl = S->classes[ci].decl;
    for (int k = 0; k < cl->iface_count; k++) {
        const char *iname = cl->ifaces ? cl->ifaces[k] : NULL;
        if (!iname || class_index(S, iname) >= 0) continue;
        AstTypeRef expected = ast_ty_object(sema_intern(S, iname));
        const char *iargs = (cl->iface_args && cl->iface_args[k])
                                ? cl->iface_args[k] : NULL;
        if (iargs && iargs[0]) {
            SemTypeVar cvars[64];
            int cn = sema_collect_class_vars(S, cl, cvars, 64);
            AstTypeRef actuals[32];
            memset(actuals, 0, sizeof(actuals));
            int an = sema_parse_src_args_ctx(S, iargs, cvars, cn, NULL,
                                             actuals, 32);
            if (an > 0) {
                char gbuf[1024];
                size_t used = 0;
                int nw = snprintf(gbuf, sizeof(gbuf), "L%s<", iname);
                if (nw > 0 && (size_t)nw < sizeof(gbuf)) {
                    used = (size_t)nw;
                    int ok = 1;
                    for (int i = 0; i < an; i++) {
                        char abuf[512];
                        const char *as = (actuals[i].sig && actuals[i].sig[0])
                                             ? actuals[i].sig : NULL;
                        if (!as && build_type_sig(S, &actuals[i], NULL, 0,
                                                  abuf, sizeof(abuf)) && abuf[0])
                            as = abuf;
                        if (!as || used + strlen(as) + 3 >= sizeof(gbuf)) {
                            ok = 0;
                            break;
                        }
                        strcpy(gbuf + used, as);
                        used += strlen(as);
                    }
                    if (ok && used + 2 < sizeof(gbuf)) {
                        gbuf[used++] = '>';
                        gbuf[used++] = ';';
                        gbuf[used] = 0;
                        expected.sig = sema_intern(S, gbuf);
                    }
                }
            }
        }
        ExtSam ext;
        memset(&ext, 0, sizeof(ext));
        if (ext_sam_load(S, expected, at, &ext) == 0) {
            AstMethod *stored = calloc(1, sizeof(*stored));
            if (!stored) {
                ext_sam_free(&ext);
                return NULL;
            }
            *stored = ext.method;
            ext.method.name = NULL;
            ext.method.params = NULL;
            ext_sam_free(&ext);
            return stored;
        }
        return NULL;
    }
    return NULL;
}

static char *sam_descriptor_dup(Sema *S, const AstMethod *sam) {
    if (sam && sam->erased_desc) return dup_text(sam->erased_desc);
    return build_ast_descriptor(S, sam);
}

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

static AstTypeRef type_lambda(Sema *S, AstExpr *e, AstTypeRef expected) {
    ExtSam ext_sam;
    memset(&ext_sam, 0, sizeof(ext_sam));
    AstMethod sam_tmp;
    AstParam sam_storage[16];
    const AstMethod *sam = NULL;
    int expected_ci = class_index(S, expected.cls);
    if (expected_ci >= 0) {
        sam = sam_find_subst(S, expected, e, &sam_tmp, sam_storage, 16);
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
        if (e->u.lambda.explicit_params && got.kind != AST_TY_VOID) {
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

    /* 鎹曡幏绫诲瀷鎸?lambda 澶栧眰鐨勫眬閮ㄥ彉閲忕‘瀹氾紱this 鏄鍥村疄渚?*/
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
    char **saved_lthrows = S->lambda_throws_names;
    int saved_lthrows_n = S->lambda_throws_count;
    S->ret_override = sam->return_type;
    S->has_ret_override = 1;
    S->lambda_join_ret = ast_ty_builtin(AST_TY_VOID);
    S->lambda_has_return = 0;
    S->lambda_return_collect = 1;
    S->lambda_throws_names = sam->throws_names;
    S->lambda_throws_count = sam->throws_count;
    AstBlock body;
    body.items = e->u.lambda.body_items;
    body.count = e->u.lambda.body_count;
    /* 表达式体 lambda 在 void 目标下按 void 兼容处理（JLS 15.27.2）：
       () -> list.add(x) 是语句表达式，不是 return 一个值。 */
    if (sam->return_type.kind == AST_TY_VOID && e->u.lambda.expr_body &&
        body.count == 1 && body.items[0].kind == AST_ST_RETURN &&
        body.items[0].expr &&
        (body.items[0].expr->kind == AST_EX_CALL ||
         body.items[0].expr->kind == AST_EX_ASSIGN ||
         body.items[0].expr->kind == AST_EX_INCDEC ||
         body.items[0].expr->kind == AST_EX_NEW_OBJECT)) {
        body.items[0].kind = AST_ST_EXPR;
    }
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
    S->lambda_throws_names = saved_lthrows;
    S->lambda_throws_count = saved_lthrows_n;
    scope_pop(S);
    if (rc != 0) {
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    /* lambda 瀹炵幇鏂规硶淇濈暀鎹曡幏涓婄晫鎻忚堪绗︼紱LambdaMetafactory 浼氫互鎿﹂櫎 SAM
       浣滀负鎺ュ彛鏂规硶绫诲瀷锛屽苟鍦ㄨ繍琛屾椂鐢熸垚鍒扮壒鍖栧疄渚嬬被鍨嬬殑妗ユ帴閫傞厤銆?*/
    ext_sam_free(&ext_sam);

    e->u.lambda.inferred_ret = inferred_ret;
    e->u.lambda.has_inferred_ret = inferred_has &&
                                   inferred_ret.kind != AST_TY_VOID;
    e->ty = expected;
    return e->ty;
}

/* 鍦ㄧ被/鎺ュ彛鐨勭户鎵垮浘閲屾寜鍚嶅瓧鎵炬柟娉曪紝骞跺绛惧悕鍋?SAM 鍏煎妫€鏌ャ€?*/
/* 方法引用实参与目标形参的兼容性：先按语义赋值判断；泛型方法引用
   在形参仍带方法类型变量（如 Class<T>）而 SAM 给的是 Class<?> 时，
   允许同一原始类型的擦除匹配，具体类型变量由后续调用点推断。 */
static int mref_param_compat(Sema *S, AstTypeRef dst, AstTypeRef src) {
    if (numeric_category(dst) >= 0 && numeric_category(src) >= 0)
        return invocation_numeric_allowed(dst, src);
    if (ty_assignable(S, dst, src)) return 1;
    if (dst.kind == AST_TY_OBJECT && src.kind == AST_TY_OBJECT &&
        dst.cls && src.cls && strcmp(dst.cls, src.cls) == 0)
        return 1;
    if (dst.kind == AST_TY_REF_ARRAY && src.kind == AST_TY_REF_ARRAY) {
        if (dst.cls && src.cls && strcmp(dst.cls, src.cls) == 0)
            return 1;
        if (dst.cls && strcmp(dst.cls, "java/lang/Object") == 0)
            return 1;
        if (dst.cls && src.cls &&
            ty_assignable(S, ast_ty_object(dst.cls), ast_ty_object(src.cls)))
            return 1;
    }
    if (dst.kind == AST_TY_STRING && src.kind == AST_TY_OBJECT && src.cls &&
        strcmp(src.cls, "java/lang/String") == 0)
        return 1;
    if (src.kind == AST_TY_STRING && dst.kind == AST_TY_OBJECT && dst.cls &&
        strcmp(dst.cls, "java/lang/String") == 0)
        return 1;
    /* 通配符捕获参数在内部可能以“组件类同名的引用数组”占位表示
       （sig 多带一层 '['），原始类相同即按可兼容处理。 */
    if (src.kind == AST_TY_REF_ARRAY && dst.kind == AST_TY_OBJECT &&
        src.cls && dst.cls && strcmp(src.cls, dst.cls) == 0)
        return 1;
    if (dst.kind == AST_TY_REF_ARRAY && src.kind == AST_TY_OBJECT &&
        src.cls && dst.cls && strcmp(src.cls, dst.cls) == 0)
        return 1;
    /* 捕获占位的 REF_ARRAY 去掉多余维度后按组件类对象参与普通子类型判断
       （如 Constructor<?> 实参对应 AnnotatedElement 形参）。 */
    if (src.kind == AST_TY_REF_ARRAY && src.cls &&
        dst.kind == AST_TY_OBJECT)
        return ty_assignable(S, dst, ast_ty_object(src.cls));
    if (dst.kind == AST_TY_REF_ARRAY && dst.cls &&
        src.kind == AST_TY_OBJECT)
        return ty_assignable(S, ast_ty_object(dst.cls), src);
    return 0;
}

static int mref_varargs_match(Sema *S, const AstMethod *m, const AstMethod *sam,
                              int off, int is_varargs) {
    if (!is_varargs || !m || !sam || m->param_count <= 0) return 0;
    int fixed = m->param_count - 1;
    if (sam->param_count < fixed + off) return 0;
    for (int k = 0; k < fixed; k++) {
        if (!mref_param_compat(S, m->params[k].type,
                               sam->params[k + off].type))
            return 0;
    }
    AstTypeRef arr = m->params[m->param_count - 1].type;
    if (!ast_ty_is_array(arr)) return 0;
    AstTypeRef elem = ast_ty_element(arr);
    for (int k = fixed + off; k < sam->param_count; k++) {
        if (!mref_param_compat(S, elem, sam->params[k].type)) return 0;
    }
    return 1;
}

static const AstMethod *find_method_ref(Sema *S, const char *owner, const char *name,
                                        int want_static, const AstMethod *sam,
                                        int bound, const AstMethod **owner_out,
                                        const AstClass **decl_out) {
    int ci = class_index(S, owner);
    if (ci < 0) return NULL;
    /* 骞垮害浼樺厛鍦版部鐖剁被涓庢帴鍙ｈ蛋锛涢€愪釜鍚屽悕鏂规硶璇曠鍚?*/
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
            if (getenv("CSGC_DEBUG_MREF") && name && strcmp(name, "of") == 0)
                fprintf(stderr, "[TRYMREF] owner=%s want_static=%d m=%s static=%d pc=%d p0k=%d p0cls=%s p0sig=%s\n",
                        owner, want_static, m->name, m->is_static, m->param_count,
                        m->param_count > 0 ? (int)m->params[0].type.kind : -1,
                        m->param_count > 0 && m->params[0].type.cls ? m->params[0].type.cls : "-",
                        m->param_count > 0 && m->params[0].type.sig ? m->params[0].type.sig : "-");
            if (m->is_ctor || !m->name || strcmp(m->name, name) != 0) continue;
            if (m->is_static != want_static) continue;
            int ok = 1;
            if (want_static) {
                if (m->param_count != sam->param_count) ok = 0;
                for (int k = 0; ok && k < m->param_count; k++) {
                    if (!mref_param_compat(S, m->params[k].type, sam->params[k].type))
                        ok = 0;
                }
                if (!ok && m->is_varargs)
                    ok = mref_varargs_match(S, m, sam, 0, 1);
            } else {
                int off = bound ? 0 : 1;
                if (m->param_count + off != sam->param_count) ok = 0;
                for (int k = 0; ok && k < m->param_count; k++) {
                    if (!mref_param_compat(S, m->params[k].type,
                                           sam->params[k + off].type)) ok = 0;
                }
                if (!ok && m->is_varargs)
                    ok = mref_varargs_match(S, m, sam, off, 1);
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
    char *sig;
    uint16_t flags;
    int owner_is_interface;
    AstMethod method;
} ExtMethodRefHit;

static void ext_method_ref_hit_free(ExtMethodRefHit *hit) {
    if (!hit) return;
    free(hit->owner);
    free(hit->name);
    free(hit->desc);
    free(hit->sig);
    free(hit->method.params);
    memset(hit, 0, sizeof(*hit));
}

static int ext_method_ref_match(Sema *S, const char *owner, const char *name,
                                const char *desc, const char *gen_sig,
                                uint16_t flags,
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
            if (!mref_param_compat(S, m.params[k].type, sam->params[k].type))
                ok = 0;
        }
        if (!ok && (flags & ACC_VARARGS))
            ok = mref_varargs_match(S, &m, sam, 0, 1);
    } else {
        int off = bound ? 0 : 1;
        if (m.param_count + off != sam->param_count) ok = 0;
        for (int k = 0; ok && k < m.param_count; k++) {
            if (!mref_param_compat(S, m.params[k].type,
                                   sam->params[k + off].type))
                ok = 0;
        }
        if (!ok && (flags & ACC_VARARGS))
            ok = mref_varargs_match(S, &m, sam, off, 1);
    }

    if (getenv("CSGC_DEBUG_NAME") && name && strcmp(name, "addLast") == 0)
        fprintf(stderr,
                "EXT_MREF owner=%s desc=%s ok=%d impl_p0(k=%d cls=%s sig=%s) sam_n=%d sam_p0(k=%d cls=%s sig=%s cv=%d)\n",
                owner, desc, ok, m.param_count > 0 ? (int)m.params[0].type.kind : -1,
                m.param_count > 0 && m.params[0].type.cls ? m.params[0].type.cls : "-",
                m.param_count > 0 && m.params[0].type.sig ? m.params[0].type.sig : "-",
                sam->param_count, sam->param_count > 0 ? (int)sam->params[0].type.kind : -1,
                sam->param_count > 0 && sam->params[0].type.cls ? sam->params[0].type.cls : "-",
                sam->param_count > 0 && sam->params[0].type.sig ? sam->params[0].type.sig : "-",
                sam->param_count > 0 ? (int)sam->params[0].type.capture_variance : 0);
    if (!ok) {
        free(m.name);
        free(m.params);
        return 0;
    }

    memset(hit, 0, sizeof(*hit));
    hit->owner = dup_text(owner);
    hit->name = m.name; /* 转移 */
    hit->desc = dup_text(desc);
    hit->sig = gen_sig ? dup_text(gen_sig) : NULL;
    hit->flags = flags;
    hit->owner_is_interface = owner_is_interface;
    hit->method = m;
    if (!hit->owner || !hit->desc) {
        ext_method_ref_hit_free(hit);
        return -1;
    }
    return 1;
}

/* 娌垮閮?class 鐨勭埗绫讳笌鎺ュ彛鏌ユ壘鏂规硶寮曠敤鐩爣銆俢lass 鏂规硶浼樺厛浜庢帴鍙ｉ粯璁ゆ柟娉曪紝
   涓?JVM 鏂规硶瑙ｆ瀽鐨勭被浼樺厛妯″瀷淇濇寔涓€鑷淬€?*/
static int sam_has_array_param(const AstMethod *sam) {
    if (!sam) return 0;
    for (int i = 0; i < sam->param_count; i++) {
        char buf[32];
        const char *d = ty_desc(sam->params[i].type, buf, sizeof(buf));
        if (d && d[0] == '[') return 1;
    }
    return 0;
}

static int ext_find_method_ref_walk(Sema *S, const char *owner,
                                    const char *name, int depth,
                                    int want_static, const AstMethod *sam,
                                    int bound, int prefer_varargs,
                                    ExtMethodRefHit *hit) {
    if (depth > 32 || !owner)
        return 0;

    /* Symtab 缓存：外部类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(owner, S->classpath);
    if (!cf) return 0;

    int owner_iface = (cf->access_flags & ACC_INTERFACE) != 0;
    int found = 0;
    for (uint16_t i = 0; i < cf->methods_count && !found; i++) {
        const MethodInfo *mi = &cf->methods[i];
        const char *mn = cf_utf8(cf, mi->name_index);
        const char *ds = cf_utf8(cf, mi->desc_index);
        if (!mn || !ds || mn[0] == '<' || strcmp(mn, name) != 0) continue;
        if (prefer_varargs && !(mi->access_flags & ACC_VARARGS)) continue;
        const char *gs = mi->signature_index ? cf_utf8(cf, mi->signature_index) : NULL;
        int rc = ext_method_ref_match(S, owner, mn, ds, gs, mi->access_flags,
                                      owner_iface, sam, bound, want_static, hit);
        if (rc < 0) {
            return -1;
        }
        if (rc > 0) found = 1;
    }

    char super_name[256] = {0};
    const char *sn = cf_cp_class_name_at(cf, cf->super_class);
    if (sn) {
        strncpy(super_name, sn, sizeof(super_name) - 1);
        super_name[sizeof(super_name) - 1] = 0;
    }

    int in = (int)cf->interfaces_count;
    char (*ifaces)[256] = NULL;
    if (!found && in > 0) {
        ifaces = calloc((size_t)in, sizeof(*ifaces));
        if (!ifaces) {
            free(ifaces);
            return -1;
        }
        for (int i = 0; i < in; i++) {
            const char *p = cf_cp_class_name_at(cf, cf->interfaces[i]);
            if (p) {
                strncpy(ifaces[i], p, sizeof(ifaces[i]) - 1);
                ifaces[i][sizeof(ifaces[i]) - 1] = 0;
            }
        }
    }

    if (!found && super_name[0]) {
        int rc = ext_find_method_ref_walk(S, super_name, name, depth + 1,
                                          want_static, sam, bound, prefer_varargs, hit);
        if (rc != 0) {
            free(ifaces);
            return rc;
        }
    }
    for (int i = 0; !found && i < in; i++) {
        if (!ifaces[i][0]) continue;
        int rc = ext_find_method_ref_walk(S, ifaces[i], name, depth + 1,
                                          want_static, sam, bound, prefer_varargs, hit);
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
    /* Symtab 缓存：外部类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(owner_bin, S->classpath);
    if (!cf) {
        fail_at(S, e->line, e->col, "no suitable constructor for method reference");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    if (cf->access_flags & (ACC_INTERFACE | ACC_ABSTRACT)) {
        char msg[224];
        snprintf(msg, sizeof(msg), "%s is abstract; cannot be instantiated",
                 owner_bin);
        fail_at(S, e->line, e->col, msg);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    ExtMethodRefHit hit;
    memset(&hit, 0, sizeof(hit));
    int found = 0;
    for (uint16_t i = 0; i < cf->methods_count && !found; i++) {
        const MethodInfo *mi = &cf->methods[i];
        const char *mn = cf_utf8(cf, mi->name_index);
        const char *ds = cf_utf8(cf, mi->desc_index);
        if (!mn || !ds || strcmp(mn, "<init>") != 0) continue;
        const char *gs = mi->signature_index ? cf_utf8(cf, mi->signature_index) : NULL;
        int rc = ext_method_ref_match(S, owner_bin, mn, ds, gs, mi->access_flags,
                                      0, sam, 1, 0, &hit);
        if (rc < 0) {
            free(owner_bin);
            fail_at(S, e->line, e->col, "out of memory");
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (rc > 0) found = 1;
    }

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

    int cret_ok = ty_assignable(S, sam->return_type, ast_ty_object(owner_bin));
    if (!cret_ok && sam->return_type.kind == AST_TY_OBJECT && sam->return_type.cls)
        cret_ok = ty_assignable(S, ast_ty_object(sam->return_type.cls),
                                ast_ty_object(owner_bin));
    if (!cret_ok) {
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

    /* owner/desc/name 宸茶浆绉荤粰 AST锛涘弬鏁板垪琛ㄤ粛鐢?hit 鐨勬竻鐞嗗嚱鏁伴噴鏀俱€?*/
    hit.owner = NULL;
    hit.desc = NULL;
    hit.name = NULL;
    ext_method_ref_hit_free(&hit);
    return e->ty;
}

/* 未绑定的实例方法引用 Owner::m 作为函数接口时，SAM 的第一个形参必须能接收
   Owner 实例（SAM 形参是 Owner 或其子类型）。目标类型推断尚未绑定泛型变量时，
   SAM 形参可能暂时擦除为 Object，此时保留宽松匹配，等目标类型回填后再细化。 */
static int mref_unbound_receiver_ok(const Sema *S, AstTypeRef owner_ty,
                                    AstTypeRef sam0) {
    if (ty_assignable(S, owner_ty, sam0)) return 1;
    if (is_ref_type(owner_ty) && sam0.kind == AST_TY_OBJECT &&
        (!sam0.cls || strcmp(sam0.cls, "java/lang/Object") == 0))
        return 1;
    return 0;
}

static int sema_count_sig_args(const char *s) {
    if (!s || !*s) return 0;
    int depth = 0, n = 1;
    for (const char *p = s; *p; p++) {
        if (*p == '<') depth++;
        else if (*p == '>') depth--;
        else if (*p == ',' && depth == 0) n++;
    }
    return n;
}

/* 方法引用作为 Function<T,...> 等泛型接口实参时，目标类型的 T 可能先擦除成
   Object；未绑定实例方法引用 Owner::m 的 instantiatedMethodType 首参必须是
   Owner（或其子类），否则 JVM LambdaMetafactory 校验会报 Invalid receiver type。 */
static const char *desc_param_end(const char *p) {
    if (!p || !*p) return p;
    while (*p == '[') p++;
    if (*p == 'L') {
        const char *semi = strchr(p, ';');
        return semi ? semi + 1 : p;
    }
    return (*p) ? p + 1 : p;
}

static char *mref_inst_desc_with_receiver(Sema *S, const AstMethod *sam,
                                          const char *sam_desc,
                                          const char *impl_desc,
                                          AstTypeRef owner_ty,
                                          int unbound_instance) {
    char *base = build_ast_descriptor(S, sam);
    if (!base || !sam_desc || sam_desc[0] != '(') return base;
    const char *ip_start[64];
    size_t ip_len[64];
    int ip_n = 0;
    if (impl_desc && impl_desc[0] == '(') {
        const char *q = impl_desc + 1;
        while (*q && *q != ')' && ip_n < 64) {
            const char *e = desc_param_end(q);
            ip_start[ip_n] = q;
            ip_len[ip_n] = (size_t)(e - q);
            ip_n++;
            q = e;
        }
    }
    char owner_desc[512];
    if (!ty_desc(owner_ty, owner_desc, sizeof(owner_desc))) owner_desc[0] = 0;
    size_t cap = strlen(sam_desc) + strlen(impl_desc ? impl_desc : "") +
                 strlen(owner_desc) + 64;
    char *out = malloc(cap);
    if (!out) return base;
    size_t olen = 0;
    out[olen++] = '(';
    const char *sp = sam_desc + 1;
    int k = 0;
    while (*sp && *sp != ')') {
        const char *se = desc_param_end(sp);
        size_t sl = (size_t)(se - sp);
        const char *use = sp;
        size_t ul = sl;
        int replaceable_obj = (sl == 18 && memcmp(sp, "Ljava/lang/Object;", 18) == 0);
        if (k == 0 && unbound_instance && owner_desc[0]) {
            use = owner_desc;
            ul = strlen(owner_desc);
        } else if (replaceable_obj && impl_desc && impl_desc[0] == '(') {
            int idx = unbound_instance ? k - 1 : k;
            if (idx >= 0 && idx < ip_n && ip_len[idx] > 0 &&
                !(ip_len[idx] == 18 &&
                  memcmp(ip_start[idx], "Ljava/lang/Object;", 18) == 0)) {
                if (ip_start[idx][0] == 'L' || ip_start[idx][0] == '[') {
                    use = ip_start[idx];
                    ul = ip_len[idx];
                } else if (ip_len[idx] == 1) {
                    const char *boxed = NULL;
                    switch (ip_start[idx][0]) {
                        case 'Z': boxed = "Ljava/lang/Boolean;"; break;
                        case 'B': boxed = "Ljava/lang/Byte;"; break;
                        case 'S': boxed = "Ljava/lang/Short;"; break;
                        case 'C': boxed = "Ljava/lang/Character;"; break;
                        case 'I': boxed = "Ljava/lang/Integer;"; break;
                        case 'J': boxed = "Ljava/lang/Long;"; break;
                        case 'F': boxed = "Ljava/lang/Float;"; break;
                        case 'D': boxed = "Ljava/lang/Double;"; break;
                    }
                    if (boxed) {
                        use = boxed;
                        ul = strlen(boxed);
                    }
                }
            }
        }
        if (olen + ul + strlen(sp) + 4 >= cap) {
            cap = (olen + ul + strlen(sp) + 64) * 2;
            char *bigger = realloc(out, cap);
            if (!bigger) { free(out); return base; }
            out = bigger;
        }
        memcpy(out + olen, use, ul);
        olen += ul;
        sp = se;
        k++;
    }
    strcpy(out + olen, sp);
    free(base);
    return out;
}

static AstTypeRef type_external_method_ref(Sema *S, AstExpr *e,
                                           const AstMethod *sam,
                                           AstTypeRef expected,
                                           char *owner_bin,
                                           AstTypeRef owner_ty) {
    int bound = !e->u.method_ref.is_type;
    ExtMethodRefHit hit;
    memset(&hit, 0, sizeof(hit));

    int pva = sam_has_array_param(sam) ? 1 : 0;
    int rc = ext_find_method_ref_walk(S, owner_bin, e->u.method_ref.name, 0,
                                     0, sam, bound, pva, &hit);
    if (rc == 0 && pva) {
        rc = ext_find_method_ref_walk(S, owner_bin, e->u.method_ref.name, 0,
                                     0, sam, bound, 0, &hit);
    }
    if (rc == 0) {
        rc = ext_find_method_ref_walk(S, owner_bin, e->u.method_ref.name, 0,
                                      1, sam, 0, pva, &hit);
    }
    if (rc == 0 && pva) {
        rc = ext_find_method_ref_walk(S, owner_bin, e->u.method_ref.name, 0,
                                      1, sam, 0, 0, &hit);
    }
    if (rc < 0) {
        fail_at(S, e->line, e->col, "out of memory");
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }
    if (rc == 0) {
        if (getenv("CSGC_DEBUG_MREF")) fprintf(stderr,"[MREF-PVA] name=%s pv=%d sam_n=%d p0k=%d p0desc=%s\n", e->u.method_ref.name, sam_has_array_param(sam), sam->param_count, sam->param_count>0?(int)sam->params[0].type.kind:-1, sam->param_count>0?ty_desc(sam->params[0].type,(char[64]){0},64):"-");
    if (getenv("CSGC_DEBUG_MREF"))
            fprintf(stderr, "[MREF-EXT-FAIL] owner=%s name=%s bound=%d sam_n=%d p0(k=%d cls=%s sig=%s)\n",
                    owner_bin ? owner_bin : "-", e->u.method_ref.name ? e->u.method_ref.name : "-",
                    bound, sam->param_count,
                    sam->param_count > 0 ? (int)sam->params[0].type.kind : -1,
                    sam->param_count > 0 && sam->params[0].type.cls ? sam->params[0].type.cls : "-",
                    sam->param_count > 0 && sam->params[0].type.sig ? sam->params[0].type.sig : "-");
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
    if (!is_static && e->u.method_ref.receiver &&
        e->u.method_ref.receiver->kind == AST_EX_IFACE_SUPER) {
        ref_kind = 7; /* REF_invokeSpecial：I.super::m 直接调用接口默认实现 */
    } else if (is_static) {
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
            !mref_unbound_receiver_ok(S, owner_ty, sam->params[0].type)) {
            if (getenv("CSGC_DEBUG_MREF")) {
                char ob[128], sb[128], ob2[128];
                fprintf(stderr,
                        "[MREF-RECV-FAIL] owner=%s(%s) sam0(k=%d cls=%s sig=%s desc=%s) name=%s\n",
                        owner_ty.cls ? owner_ty.cls : "-",
                        ty_desc(owner_ty, ob, sizeof(ob)) ? ob : "-",
                        sam->param_count > 0 ? (int)sam->params[0].type.kind : -1,
                        sam->param_count > 0 && sam->params[0].type.cls
                            ? sam->params[0].type.cls : "-",
                        sam->param_count > 0 && sam->params[0].type.sig
                            ? sam->params[0].type.sig : "-",
                        sam->param_count > 0 && ty_desc(sam->params[0].type, sb, sizeof(sb))
                            ? sb : "-",
                        e->u.method_ref.name ? e->u.method_ref.name : "-");
                (void)ob2;
            }
            fail_at(S, e->line, e->col,
                    "method reference receiver type does not match functional interface");
            ext_method_ref_hit_free(&hit);
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
    }

    /* 静态泛型方法引用可按 SAM 返回目标反推方法类型变量：
       如 Collections::emptyList 对应 Supplier<Collection<String>>，
       由 List<T> -> Collection<String> 推出 T=String。 */
    if (hit.sig && is_static && !e->u.method_ref.is_ctor &&
        sam->return_type.kind != AST_TY_VOID) {
        char sam_ret_buf[1024];
        const char *sam_ret_sig = sam->return_type.sig;
        if ((!sam_ret_sig || !sam_ret_sig[0]) &&
            build_type_sig(S, &sam->return_type, NULL, 0, sam_ret_buf,
                           sizeof(sam_ret_buf)) && sam_ret_buf[0])
            sam_ret_sig = sam_ret_buf;
        const char *q = hit.sig;
        if (*q == '<') {
            int d = 0;
            while (*q) {
                if (*q == '<') d++;
                else if (*q == '>') { d--; if (d == 0) { q++; break; } }
                q++;
            }
        }
        if (*q == '(') {
            while (*q && *q != ')') q++;
            if (*q == ')') q++;
            const char *rs = q;
            const char *re = rs && *rs ? generic_sig_skip_type(rs) : NULL;
            if (sam_ret_sig && rs && re && re > rs) {
                ExtTypeMap cmap, mmap;
                memset(&cmap, 0, sizeof(cmap));
                memset(&mmap, 0, sizeof(mmap));
                char praw[256], sraw[256];
                const char *pab = NULL, *pae = NULL, *sab = NULL, *sae = NULL;
                const char *pnext = NULL, *snext = NULL;
                if (generic_sig_class_parts(rs, praw, sizeof(praw), &pab,
                                            &pae, &pnext) &&
                    generic_sig_class_parts(sam_ret_sig, sraw, sizeof(sraw),
                                            &sab, &sae, &snext) &&
                    strcmp(praw, sraw) != 0) {
                    char pfull[1024];
                    size_t plen = (size_t)(pnext - rs);
                    if (plen > 0 && plen < sizeof(pfull)) {
                        memcpy(pfull, rs, plen);
                        pfull[plen] = 0;
                        if (pab && pae && sab && sae &&
                        (pae > pab) == (sae > sab)) {
                        char pabuf[1024], sabuf[1024];
                        size_t pbl = (size_t)(pae - pab), sbl = (size_t)(sae - sab);
                        if (pbl < sizeof(pabuf) && sbl < sizeof(sabuf)) {
                            memcpy(pabuf, pab, pbl);
                            pabuf[pbl] = 0;
                            memcpy(sabuf, sab, sbl);
                            sabuf[sbl] = 0;
                            if (sema_count_sig_args(pabuf) ==
                                sema_count_sig_args(sabuf))
                                infer_match_args(S, pabuf, pabuf + pbl,
                                                 sabuf, sabuf + sbl,
                                                 &cmap, &mmap, NULL, 0);
                        }
                    } else if (getenv("CSGC_DEBUG_INFER"))
                        fprintf(stderr, "[MREF-RET-NOMATCH] praw=%s sraw=%s\n",
                                praw, sraw);
                    }
                } else {
                    infer_match_seg(S, rs, re, sam_ret_sig,
                                    sam_ret_sig + strlen(sam_ret_sig),
                                    &cmap, &mmap, NULL, 0);
                }
                AstTypeRef refined;
                if (generic_sig_parse_type(S, rs, &cmap, &mmap, &refined,
                                           NULL) &&
                    refined.kind != AST_TY_VOID)
                    hit.method.return_type = refined;
                if (getenv("CSGC_DEBUG_INFER"))
                    fprintf(stderr, "[MREF-RET-INF] rs=%.*s target=%s cnt=%d v0=%s w=%c sig=%s/%s\n",
                            (int)(re - rs), rs, sam_ret_sig, mmap.count,
                            mmap.count > 0 ? mmap.items[0].name : "-",
                            mmap.count > 0 ? mmap.items[0].wildcard : '0',
                            refined.cls ? refined.cls : "-",
                            refined.sig ? refined.sig : "-");
            }
        }
    }
    int mr_ret_ok = sam->return_type.kind == AST_TY_VOID ||
                    ty_assignable(S, sam->return_type, hit.method.return_type);
    /* 原始类型（raw）上调用的方法返回擦除后的 Object，按未检查转换接受
       （如 DeferredLogFactory f = Supplier::get）。 */
    if (!mr_ret_ok && hit.method.return_type.kind == AST_TY_OBJECT &&
        hit.method.return_type.cls &&
        strcmp(hit.method.return_type.cls, "java/lang/Object") == 0 &&
        is_ref_type(sam->return_type))
        mr_ret_ok = 1;
    if (!mr_ret_ok) {
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "[MREF-RET-FAIL] name=%s sam_ret=%s/%s impl_ret=%s/%s desc=%s\n",
                    e->u.method_ref.name ? e->u.method_ref.name : "-",
                    sam->return_type.cls ? sam->return_type.cls : "-",
                    sam->return_type.sig ? sam->return_type.sig : "-",
                    hit.method.return_type.cls ? hit.method.return_type.cls : "-",
                    hit.method.return_type.sig ? hit.method.return_type.sig : "-",
                    hit.desc ? hit.desc : "-");
        fail_at(S, e->line, e->col,
                "method reference return type does not match functional interface");
        ext_method_ref_hit_free(&hit);
        free(owner_bin);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char *sam_desc = sam_descriptor_dup(S, sam);
    char *inst_desc = mref_inst_desc_with_receiver(
        S, sam, sam_desc, hit.desc, owner_ty, !bound && !is_static);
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

    e->u.method_ref.iface = expected;
    e->u.method_ref.impl_owner_iface = hit.owner_is_interface ? 1 : 0;
    e->u.method_ref.sam_name = sam_name;
    e->u.method_ref.sam_desc = sam_desc;
    e->u.method_ref.inst_desc = inst_desc;
    e->u.method_ref.sam_ret = sam->return_type;
    e->u.method_ref.impl_ret = hit.method.return_type;
    /* 外部未绑定实例方法引用（List::stream）：从方法签名取出返回类型，
       用 SAM 首参的泛型视图（List<String>）替换接收者类类型变量。 */
    if (hit.sig && !is_static &&
        ((!bound && sam->param_count > 0 && sam->params[0].type.sig) ||
         (bound && owner_ty.sig && owner_ty.sig[0]))) {
        const char *recv_sig = (!bound) ? sam->params[0].type.sig
                                        : owner_ty.sig;
        const char *q = hit.sig;
        if (*q == '<') {
            int d = 0;
            while (*q) {
                if (*q == '<') d++;
                else if (*q == '>') { d--; if (d == 0) { q++; break; } }
                q++;
            }
        }
        if (*q == '(') {
            while (*q && *q != ')') q++;
            if (*q == ')') q++;
            const char *rs = q;
            ExtTypeMap cmap;
            /* recv_sig 的 raw 类不一定是方法声明类（如 Collection::stream 的
               接收者是 List<E>，stream 声明在 Collection）：按接收者实际 raw 类
               建立到声明类的继承映射，才能把 E 代入返回值 Stream<E>。 */
            const char *recv_owner = owner_bin;
            char recv_raw[256];
            if (recv_sig && *recv_sig == 'L' &&
                generic_sig_class_parts(recv_sig, recv_raw, sizeof(recv_raw),
                                        NULL, NULL, NULL))
                recv_owner = recv_raw;
            int cmok = *rs && ext_generic_decl_map_with_sig(S, recv_owner,
                                                     recv_sig,
                                                     hit.owner, &cmap);
            if (cmok) {
                AstTypeRef refined;
                if (generic_sig_parse_type(S, rs, &cmap, NULL, &refined,
                                           NULL) &&
                    refined.kind != AST_TY_VOID)
                    e->u.method_ref.impl_ret = refined;
            }
        }
    }
    /* 静态泛型方法引用：从 SAM 形参泛型签名推断方法类型变量
       （如 Stream::of 对应 Class<?>[] -> Stream<Class<?>>）。 */
    if (hit.sig && is_static && sam->param_count > 0) {
        const char *q = hit.sig;
        if (*q == '<') {
            int d = 0;
            while (*q) {
                if (*q == '<') d++;
                else if (*q == '>') { d--; if (d == 0) { q++; break; } }
                q++;
            }
        }
        if (*q == '(') {
            const char *ps = q + 1;
            const char *pe = strchr(ps, ')');
            if (pe) {
                char asig[1024];
                size_t alen = 0;
                int asok = 1;
                for (int k = 0; k < sam->param_count; k++) {
                    char abuf[512];
                    const char *s = sam->params[k].type.sig;
                    if (!s || !s[0]) {
                        if (build_type_sig(S, &sam->params[k].type, NULL, 0,
                                           abuf, sizeof(abuf)) && abuf[0])
                            s = abuf;
                    }
                    if (!s || !s[0]) { asok = 0; break; }
                    if (alen && alen + 1 < sizeof(asig)) asig[alen++] = ',';
                    size_t sl = strlen(s);
                    if (alen + sl >= sizeof(asig)) { asok = 0; break; }
                    memcpy(asig + alen, s, sl);
                    alen += sl;
                }
                if (asok && alen < sizeof(asig)) {
                    asig[alen] = 0;
                    ExtTypeMap cmap, mmap;
                    memset(&cmap, 0, sizeof(cmap));
                    memset(&mmap, 0, sizeof(mmap));
                    infer_match_args(S, ps, pe, asig, asig + alen,
                                     &cmap, &mmap, NULL, 0);
                    const char *rs = pe + 1;
                    AstTypeRef refined;
                    if (*rs && generic_sig_parse_type(S, rs, &cmap, &mmap,
                                                      &refined, NULL) &&
                        refined.kind != AST_TY_VOID)
                        e->u.method_ref.impl_ret = refined;
                }
            }
        }
    }
    if (getenv("CSGC_DEBUG_INFER"))
        fprintf(stderr, "MREF-EXT name=%s owner=%s desc=%s sig=%s ret=%s(%s)\n",
                e->u.method_ref.name ? e->u.method_ref.name : "-",
                owner_bin ? owner_bin : "-", hit.desc ? hit.desc : "-",
                hit.sig ? hit.sig : "-",
                e->u.method_ref.impl_ret.cls ? e->u.method_ref.impl_ret.cls : "-",
                e->u.method_ref.impl_ret.sig ? e->u.method_ref.impl_ret.sig : "-");
    free(owner_bin);
    e->u.method_ref.impl_owner = hit.owner;
    e->u.method_ref.impl_name = impl_name;
    e->u.method_ref.impl_desc = hit.desc;
    e->u.method_ref.ref_kind = ref_kind;
    e->ty = expected;

    /* owner/desc/name 宸茶浆绉荤粰 AST锛涘弬鏁板垪琛ㄤ粛鐢?hit 鐨勬竻鐞嗗嚱鏁伴噴鏀俱€?*/
    hit.owner = NULL;
    hit.desc = NULL;
    hit.name = NULL;
    ext_method_ref_hit_free(&hit);
    return e->ty;
}

/* 本地方法引用命中继承自泛型父类的方法时，返回类型里的类型变量可能尚未
   代入接收者视图（如 Abstract<C, I, B>.createIndicator 的 I）。按接收者
   类及其父类声明的类型变量上界（erasure）判定兼容性。 */
static int mref_return_assignable_with_bound(Sema *S, AstTypeRef dst,
                                             AstTypeRef src,
                                             const char *owner_bin) {
    if (ty_assignable(S, dst, src)) return 1;
    if (!src.cls || src.kind != AST_TY_OBJECT || !src.sig) return 0;
    char vn[64];
    if (!generic_sig_var_name(src.sig, vn, sizeof(vn))) return 0;
    int ci = class_index(S, owner_bin);
    for (int guard = 0; ci >= 0 && guard < 32; guard++) {
        const AstClass *cl = S->classes[ci].decl;
        if (cl) {
            SemTypeVar cvars[64];
            int cn = sema_collect_class_vars(S, cl, cvars, 64);
            for (int k = 0; k < cn; k++) {
                if (strcmp(cvars[k].name, vn) != 0 || !cvars[k].erasure ||
                    strcmp(cvars[k].erasure, vn) == 0)
                    continue;
                if (ty_assignable(S, dst, ast_ty_object(cvars[k].erasure)))
                    return 1;
            }
        }
        int sup = S->classes[ci].super;
        ci = sup;
    }
    return 0;
}

static AstTypeRef type_method_ref(Sema *S, AstExpr *e, AstTypeRef expected) {
    ExtSam ext_sam;
    memset(&ext_sam, 0, sizeof(ext_sam));
    AstMethod sam_tmp;
    AstParam sam_storage[16];
    const AstMethod *sam = NULL;
    if (class_index(S, expected.cls) >= 0) {
        sam = sam_find_subst(S, expected, e, &sam_tmp, sam_storage, 16);
    } else if (ext_sam_load(S, expected, e, &ext_sam) == 0) {
        sam = &ext_sam.method;
    }
    if (!sam) {
        /* 无目标类型的构造器方法引用（如 .map(D::new) 后直接接 .toList()）：
           返回类型由被构造的类唯一确定，先记下 impl_ret 供外层泛型返回推断用。 */
        if (e->u.method_ref.is_ctor && e->u.method_ref.is_type) {
            char *ob = NULL;
            if (resolve_mref_owner_binary(S, e->u.method_ref.type_name, e->line,
                                         e->col, &ob) == 0 && ob) {
                e->u.method_ref.impl_ret =
                    ast_ty_object(sema_intern(S, ob));
            }
            free(ob);
        }
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    char *owner_bin = NULL;
    AstTypeRef owner_ty = ast_ty_builtin(AST_TY_VOID);
    if (e->u.method_ref.is_type) {
        if (resolve_mref_owner_binary(S, e->u.method_ref.type_name, e->line, e->col,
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
        if (owner_ty.kind == AST_TY_STRING)
            owner_ty = ast_ty_object("java/lang/String");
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

    if (owner_bin[0] == '[' && e->u.method_ref.is_ctor) {
        AstTypeRef arr_ty = ast_ty_from_array_binary(S, owner_bin);
        if (arr_ty.kind == AST_TY_VOID) {
            fail_at(S, e->line, e->col, "unsupported array type in method reference");
            free(owner_bin);
            ext_sam_free(&ext_sam);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (sam->param_count != 1 ||
            (sam->params[0].type.kind != AST_TY_INT &&
             unboxed_type_ref(sam->params[0].type).kind != AST_TY_INT)) {
            fail_at(S, e->line, e->col,
                    "array constructor reference requires an int parameter");
            free(owner_bin);
            ext_sam_free(&ext_sam);
            return ast_ty_builtin(AST_TY_VOID);
        }
        if (!ty_assignable(S, sam->return_type, arr_ty) &&
            !(sam->return_type.kind == AST_TY_OBJECT && !sam->return_type.cls)) {
            fail_at(S, e->line, e->col,
                    "constructor reference return type does not match functional interface");
            free(owner_bin);
            ext_sam_free(&ext_sam);
            return ast_ty_builtin(AST_TY_VOID);
        }
        char *sam_name = dup_text(sam->name);
        char *sam_desc = sam_descriptor_dup(S, sam);
        char *inst_desc = build_ast_descriptor(S, sam);
        char *impl_name = dup_text("<init>");
        if (!sam_name || !sam_desc || !inst_desc || !impl_name) {
            free(sam_name); free(sam_desc); free(inst_desc); free(impl_name);
            free(owner_bin);
            ext_sam_free(&ext_sam);
            fail_at(S, e->line, e->col, "out of memory");
            return ast_ty_builtin(AST_TY_VOID);
        }
        e->u.method_ref.iface = expected;
        e->u.method_ref.impl_owner_iface = 0;
        e->u.method_ref.sam_name = sam_name;
        e->u.method_ref.sam_desc = sam_desc;
        e->u.method_ref.inst_desc = inst_desc;
        e->u.method_ref.sam_ret = sam->return_type;
        e->u.method_ref.impl_ret = arr_ty;
        e->u.method_ref.impl_owner = owner_bin;
        e->u.method_ref.impl_name = impl_name;
        e->u.method_ref.impl_desc = dup_text(sam_desc);
        e->u.method_ref.ref_kind = 8;
        ext_sam_free(&ext_sam);
        e->ty = expected;
        return e->ty;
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
    int mref_unbound_instance = 0;
    AstMethod gen_impl;
    int use_gen_impl = 0;
    const AstMethod *orig_impl = NULL;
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
        int cret_ok = ty_assignable(S, sam->return_type, ast_ty_object(owner_bin));
        if (!cret_ok && sam->return_type.kind == AST_TY_OBJECT &&
            sam->return_type.cls)
            cret_ok = ty_assignable(S, ast_ty_object(sam->return_type.cls),
                                    ast_ty_object(owner_bin));
        if (!cret_ok) {
            fail_at(S, e->line, e->col,
                    "constructor reference return type does not match functional interface");
            free(owner_bin);
            return ast_ty_builtin(AST_TY_VOID);
        }
        ref_kind = 8; /* REF_newInvokeSpecial */
    } else {
        int bound = !e->u.method_ref.is_type;
        /* 鍏堣瘯瀹炰緥鏂规硶锛堢粦瀹氭帴鏀惰€呮垨鏈粦瀹氭帴鏀惰€咃級锛屽啀璇曢潤鎬佹柟娉?*/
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
            /* 本地类继承外部父类（如 extends SimpleModule）时，方法引用可在
               外部父类链上匹配。 */
            const char *ext_sup = NULL;
            int sci = ci;
            for (int guard = 0; guard < 32 && sci >= 0; guard++) {
                const AstClass *scl = S->classes[sci].decl;
                if (!scl || !scl->super_name) break;
                if (class_index(S, scl->super_name) >= 0) {
                    sci = class_index(S, scl->super_name);
                    continue;
                }
                ext_sup = scl->super_name;
                break;
            }
            if (!ext_sup) {
                /* 本地接口继承外部接口（如 Mapper extends BaseMapper<T>）。 */
                const char *queue[64];
                int qn = 0, qi = 0;
                const AstClass *c0 = S->classes[ci].decl;
                for (int k = 0; c0 && c0->ifaces && k < c0->iface_count && qn < 64; k++)
                    queue[qn++] = c0->ifaces[k];
                while (qi < qn && !ext_sup) {
                    const char *nm = queue[qi++];
                    if (!nm) continue;
                    int idx = class_index(S, nm);
                    if (idx >= 0) {
                        const AstClass *sc = S->classes[idx].decl;
                        for (int k = 0; sc && sc->ifaces && k < sc->iface_count && qn < 64; k++)
                            queue[qn++] = sc->ifaces[k];
                    } else if (cp_has_class(S->classpath, nm)) {
                        ext_sup = nm;
                    }
                }
            }
            if (ext_sup && class_index(S, ext_sup) < 0) {
                char *ext_dup = dup_text(ext_sup);
                if (ext_dup) {
                    AstTypeRef result = type_external_method_ref(
                        S, e, sam, expected, ext_dup, owner_ty);
                    free(owner_bin);
                    ext_sam_free(&ext_sam);
                    return result;
                }
            }
            if (getenv("CSGC_DEBUG_MREF"))
                fprintf(stderr, "[MREF-LOCAL-FAIL] owner=%s name=%s bound=%d sam_n=%d p0(k=%d cls=%s sig=%s)\n",
                        owner_bin ? owner_bin : "-", e->u.method_ref.name ? e->u.method_ref.name : "-",
                        bound, sam->param_count,
                        sam->param_count > 0 ? (int)sam->params[0].type.kind : -1,
                        sam->param_count > 0 && sam->params[0].type.cls ? sam->params[0].type.cls : "-",
                        sam->param_count > 0 && sam->params[0].type.sig ? sam->params[0].type.sig : "-");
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
        /* 本地泛型方法引用（如 <T> Consumer<T> option(Option<T>)）：
           用目标函数式接口形参推断方法类型变量，再检查返回类型。 */
        if (impl->type_params && impl->type_params[0]) {
            int off = (!bound && !impl->is_static) ? 1 : 0;
            int gac = sam->param_count - off;
            if (gac >= 0 && gac == impl->param_count && gac <= 16) {
                orig_impl = impl;
                AstExpr fake[16];
                AstExpr *fakep[16];
                for (int k = 0; k < gac; k++) {
                    memset(&fake[k], 0, sizeof(fake[k]));
                    fake[k].kind = AST_EX_NAME;
                    fake[k].ty = sam->params[k + off].type;
                    fakep[k] = &fake[k];
                }
                if (local_generic_apply_method(
                        S, S->classes[ci].decl, owner_ty.sig,
                        fakep, gac, impl, &gen_impl, NULL) == 0) {
                    impl = &gen_impl;
                    use_gen_impl = 1;
                }
            }
        }
        if (!bound && ref_kind != 6) {
            /* 鏈粦瀹氬疄渚嬪紩鐢細SAM 鐨勭涓€涓弬鏁版槸鎺ユ敹鑰?*/
            if (sam->param_count < 1 ||
                !mref_unbound_receiver_ok(S, owner_ty, sam->params[0].type)) {
                if (getenv("CSGC_DEBUG_MREF"))
                    fprintf(stderr, "[MREF] sam=%.*s pc=%d p0(k=%d cls=%s sig=%s) owner(k=%d cls=%s) iface=%s\n",
                            (int)(sam->name ? strlen(sam->name) : 0), sam->name ? sam->name : "",
                            sam->param_count, (int)sam->params[0].type.kind,
                            sam->params[0].type.cls ? sam->params[0].type.cls : "-",
                            sam->params[0].type.sig ? sam->params[0].type.sig : "-",
                            (int)owner_ty.kind, owner_ty.cls ? owner_ty.cls : "-",
                            expected.cls ? expected.cls : "-");
                fail_at(S, e->line, e->col,
                        "method reference receiver type does not match functional interface");
                free(owner_bin);
                if (use_gen_impl) free(gen_impl.params);
                return ast_ty_builtin(AST_TY_VOID);
            }
        }
        if (impl->access == AST_ACCESS_PRIVATE && !impl->is_static) {
            ref_kind = 7; /* invokespecial */
        }
        if (e->u.method_ref.receiver &&
            e->u.method_ref.receiver->kind == AST_EX_IFACE_SUPER) {
            ref_kind = 7; /* I.super::m 直接调用接口默认实现 */
        }
    }

    mref_unbound_instance = e->u.method_ref.is_type &&
                            !e->u.method_ref.is_ctor && ref_kind != 6 &&
                            ref_kind != 8;
    if (!e->u.method_ref.is_ctor && sam->return_type.kind != AST_TY_VOID) {
        int mref_ret_ok = mref_return_assignable_with_bound(S, sam->return_type,
                                                             impl->return_type, owner_bin);
        /* 本地泛型方法引用：声明泛型签名与 SAM 完全一致（同型参名/同参数化返回），
           形参中的 SAM 方法类型变量在推断结果里只能保留为 Object，按 alpha 等价放行。 */
        if (!mref_ret_ok && use_gen_impl && orig_impl &&
            orig_impl->generic_sig && sam->generic_sig &&
            strcmp(orig_impl->generic_sig, sam->generic_sig) == 0) {
            mref_ret_ok = 1;
            gen_impl.return_type = sam->return_type;
        } else if (!mref_ret_ok && use_gen_impl &&
                   sam->return_type.cls && impl->return_type.cls &&
                   strcmp(sam->return_type.cls, impl->return_type.cls) == 0 &&
                   impl->return_type.sig && strchr(impl->return_type.sig, '*')) {
            /* 泛型方法推断出无界通配符返回（如 Bindable<?>），目标同原始类，
               未定类型变量可按目标实例化为 Object，按兼容放行。 */
            mref_ret_ok = 1;
            gen_impl.return_type = sam->return_type;
        }
        if (!mref_ret_ok) {
        if (getenv("CSGC_DEBUG_INFER"))
            fprintf(stderr, "[MREF-LOCAL-RET-FAIL] owner=%s name=%s sam_ret=%s/%s/%s impl_ret=%s/%s/%s\n",
                    owner_bin ? owner_bin : "-", e->u.method_ref.name ? e->u.method_ref.name : "-",
                    sam->return_type.cls ? sam->return_type.cls : "-",
                    sam->return_type.sig ? sam->return_type.sig : "-", ty_display(sam->return_type),
                    impl->return_type.cls ? impl->return_type.cls : "-",
                    impl->return_type.sig ? impl->return_type.sig : "-", ty_display(impl->return_type));
        fail_at(S, e->line, e->col,
                "method reference return type does not match functional interface");
        free(owner_bin);
        if (use_gen_impl) free(gen_impl.params);
        return ast_ty_builtin(AST_TY_VOID);
        }
    }

    char *desc = build_ast_descriptor(S,
                                       use_gen_impl && orig_impl ? orig_impl : impl);
    if (!desc) {
        fail_at(S, e->line, e->col, "out of memory");
        free(owner_bin);
        if (use_gen_impl) free(gen_impl.params);
        return ast_ty_builtin(AST_TY_VOID);
    }
    char *sam_name = dup_text(sam->name);
    char *sam_desc = sam_descriptor_dup(S, sam);
    char *inst_desc = mref_inst_desc_with_receiver(
        S, sam, sam_desc, desc, owner_ty, mref_unbound_instance);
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
        if (use_gen_impl) free(gen_impl.params);
        ext_sam_free(&ext_sam);
        return ast_ty_builtin(AST_TY_VOID);
    }

    e->u.method_ref.iface = expected;
    e->u.method_ref.impl_owner_iface = (decl && decl->is_interface) ? 1 : 0;
    e->u.method_ref.sam_name = sam_name;
    e->u.method_ref.sam_desc = sam_desc;
    e->u.method_ref.inst_desc = inst_desc;
    e->u.method_ref.sam_ret = sam->return_type;
    e->u.method_ref.impl_ret = e->u.method_ref.is_ctor
                                   ? ast_ty_object(sema_intern(S, owner_bin))
                                   : impl->return_type;
    e->u.method_ref.impl_owner = owner_bin;
    e->u.method_ref.impl_name = impl_name;
    e->u.method_ref.impl_desc = desc;
    e->u.method_ref.ref_kind = ref_kind;
    if (e->u.method_ref.is_type) {
        /* 绫诲瀷闄愬畾淇濇寔涓嶅彉锛涚粦瀹氭帴鏀惰€呭凡鏄〃杈惧紡 */
    }
    ext_sam_free(&ext_sam);
    if (use_gen_impl) free(gen_impl.params);
    e->ty = expected;
    return e->ty;
}

/* 寮曠敤璧嬪€?杩斿洖/瀛楁鐩爣涓嬬殑涓夊厓 poly 鎺ㄦ柇銆?   浠呭綋涓や釜鍒嗘敮閮借兘鎸夎祴鍊间笂涓嬫枃閫傞厤鐩爣鏃舵墠鏀瑰啓 AST锛涘惁鍒欏洖閫€鍒扮嫭绔嬩笁鍏冪被鍨?   鎺ㄦ柇锛岀敱鍘熸湁璧嬪€?杩斿洖璺緞浜х敓鍏煎鏃ф祴璇曠殑璇婃柇銆傚寘瑁呯洰鏍囧拰鍘熷鐩爣宸茬敱
   鏁板€兼潯浠舵彁鍗?+ 澶栧眰瑁呯/鎷嗙瑕嗙洊锛岃繖閲屼笉閲嶅杩涘叆銆?*/
static AstTypeRef type_of_poly_cond(Sema *S, AstExpr *e, AstTypeRef expected) {
    if (!is_ref_type(expected) ||
        (expected.kind == AST_TY_OBJECT && !expected.cls) ||
        (expected.kind == AST_TY_OBJECT && expected.cls &&
         strcmp(expected.cls, "java/lang/Object") == 0 &&
         (!expected.sig || strcmp(expected.sig, "Ljava/lang/Object;") == 0))) {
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
    int cond_mark = S->locals.count;
    for (int i = 0; i < 2; i++) {
        /* 嵌套条件本身也是 poly 表达式：把同一外层目标继续下传，
           避免内层先按自然 lub 合并成另一个公共接口。 */
        if (scope_push(S, cond_mark) != 0) return ast_ty_builtin(AST_TY_VOID);
        if ((i == 0 ? declare_true_patterns(S, cond)
                    : declare_false_patterns(S, cond)) != 0) {
            scope_pop(S);
            return ast_ty_builtin(AST_TY_VOID);
        }
        branch_types[i] = type_of_expected(S, *branches[i], expected);
        scope_pop(S);
        if (S->failed) return ast_ty_builtin(AST_TY_VOID);
        /* 鍘熷/鍖呰娣峰悎鏁板€间笁鍏冪户缁蛋鏃㈡湁鎷嗙鎻愬崌涓庡灞傝绠遍€傞厤锛?           鏁扮粍鍒嗘敮涔熸寜寮曠敤澶勭悊锛屾墠鑳芥妸 Serializable/Cloneable 鐩爣缁х画涓嬩紶銆?*/
        int bt_ok = is_ref_type(branch_types[i]) &&
                    unboxed_type_ref(branch_types[i]).kind == AST_TY_VOID &&
                    ty_assignable(S, expected, branch_types[i]);
        if (!bt_ok && !is_ref_type(branch_types[i]) &&
            branch_types[i].kind != AST_TY_VOID &&
            ty_assignable(S, expected, boxed_type_ref(branch_types[i])))
            bt_ok = 1;
        if (!bt_ok) {
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "POLYCOND_BAD i=%d bt(k=%d cls=%s sig=%s) exp(k=%d cls=%s sig=%s)\n",
                        i, (int)branch_types[i].kind,
                        branch_types[i].cls ? branch_types[i].cls : "-",
                        branch_types[i].sig ? branch_types[i].sig : "-",
                        (int)expected.kind, expected.cls ? expected.cls : "-",
                        expected.sig ? expected.sig : "-");
            return type_of(S, e);
        }
    }

    /* 鑷劧 lub 宸茬粡鏄洰鏍囧瓙绫诲瀷鏃讹紝鏃х殑涓夊厓姹囧悎 + 璧嬪€奸€傞厤璺緞鏇寸ǔ瀹氾紝
       涓嶉澶栨彃鍏ョ洰鏍?checkcast銆傚彧鏈夋暟缁?澶氬叕鍏辨帴鍙ｉ€夋嫨浜嗘洿瀹界被鍨嬬瓑鍦烘櫙鎵?       鍦ㄨ繖閲屾寜鐩爣绫诲瀷鏀瑰啓銆?*/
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
    (void)natural_join;
    if (ct.kind != AST_TY_BOOL &&
        adapt_unbox_expr(S, &e->u.cond.cond, ast_ty_builtin(AST_TY_BOOL)) != 0)
        return ast_ty_builtin(AST_TY_VOID);

    for (int i = 0; i < 2; i++) {
        AstExpr **bp = branches[i];
        if (adapt_assignment_expr(S, bp, expected, 0) != 0)
            return ast_ty_builtin(AST_TY_VOID);
        AstTypeRef bt = (*bp)->ty;
        if (!ty_assignable(S, expected, bt)) {
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "POLYCOND_ADAPT_BAD i=%d bt(k=%d cls=%s sig=%s) exp(k=%d cls=%s sig=%s) astkind=%d\n",
                        i, (int)bt.kind, bt.cls ? bt.cls : "-", bt.sig ? bt.sig : "-",
                        (int)expected.kind, expected.cls ? expected.cls : "-",
                        expected.sig ? expected.sig : "-", (int)(*bp)->kind);
            return type_of(S, e);
        }
        /* 涓や釜涓嶅悓鏁扮粍鐨勮嚜鐒跺悎骞剁被鍨嬪父鏄?Object锛屼絾鍏剁粍浠朵笉鍚屾椂鏃犳硶褰㈡垚
           Serializable/Cloneable 缁熶竴楠岃瘉甯э紱鎸夌洰鏍囩被鍨嬭ˉ checkcast銆?*/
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

static int scan_switch_yields_block(Sema *S, const AstBlock *b,
                                    AstTypeRef *res, int *has);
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
            return scan_switch_yields_block(S, &s->then_block, res, has);
        case AST_ST_IF:
            if (scan_switch_yields_block(S, &s->then_block, res, has) != 0)
                return -1;
            return scan_switch_yields_block(S, &s->else_block, res, has);
        case AST_ST_WHILE:
        case AST_ST_DO:
            return scan_switch_yields_block(S, &s->then_block, res, has);
        case AST_ST_FOR:
            return scan_switch_yields_block(S, &s->for_body, res, has);
        case AST_ST_SWITCH:
            for (int i = 0; i < s->case_count; i++) {
                if (scan_switch_yields_block(S, &s->cases[i].body, res, has) != 0)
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
                if (scan_switch_yields_block(S, &s->catches[i].body,
                                             res, has) != 0)
                    return -1;
            if (s->has_finally &&
                scan_switch_yields_block(S, &s->finally_block, res, has) != 0)
                return -1;
            return 0;
        default:
            return 0;
    }
}

static int scan_switch_yields_block(Sema *S, const AstBlock *b,
                                    AstTypeRef *res, int *has) {
    if (!b) return 0;
    if (scope_push(S, S->locals.count) != 0) {
        fail_at(S, 1, 1, "out of memory");
        return -1;
    }
    for (int i = 0; i < b->count; i++) {
        const AstStmt *it = &b->items[i];
        /* yield 的类型扫描早于正式 typecheck_block，必须先把块内已声明的
           局部变量放进临时作用域，否则 yield 引用同块局部变量会被判未声明。 */
        if (it->kind == AST_ST_DECL && it->name && it->type.kind != AST_TY_VOID) {
            if (locals_add(S, it->name, it->type, it->line, it->col) < 0) {
                scope_pop(S);
                return -1;
            }
        }
        if (scan_switch_yields(S, it, res, has) != 0) {
            scope_pop(S);
            return -1;
        }
    }
    scope_pop(S);
    return S->failed ? -1 : 0;
}

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected);

/* 鎸夌洰鏍囨暟缁勭被鍨嬫鏌?{ ... }锛氬厓绱犳寜鐩爣缁勪欢绫诲瀷浼犳挱锛堟敮鎸佸祵濂楀垵濮嬪寲鍣級銆?*/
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

/* 鍖垮悕绫绘瀯閫犲櫒鍚堟垚锛氭寜琚户鎵跨被鐨勫疄鍙傞€夊畾 super 鏋勯€犲櫒锛屾妸鍏跺舰鍙傝拷鍔犲埌鍖垮悕绫?   鏋勯€犲櫒锛堜綅浜?this$0/鎹曡幏鍙傛暟涔嬪悗锛夛紝骞舵妸闅愬紡 super() 鏀瑰啓涓?super(p0,...)銆?*/
static int patch_anon_ctor(Sema *S, AstExpr *e, const char *anon_cls) {
    int ai = class_index(S, anon_cls);
    if (ai < 0) return 0;
    AstClass *ac = (AstClass *)S->classes[ai].decl;
    if (!ac || !ac->is_anonymous) return 0;
    const char *base = e->u.new_object.anon_base;
    if (!base) base = ac->super_name;
    if (!base) return 0;
    int prep = (ac->has_outer_this ? 1 : 0) + ac->capture_count;
    AstMethod *ctor = NULL;
    for (int i = 0; i < ac->method_count; i++)
        if (ac->methods[i].is_ctor) { ctor = &ac->methods[i]; break; }
    if (!ctor || ctor->param_count != prep) return 0;
    int user_argc = e->u.new_object.arg_count - prep;
    if (user_argc <= 0) return 0;
    AstExpr **uargs = e->u.new_object.args + prep;
    AstParam *sp = NULL;
    int spn = 0;
    int base_skip = 0;
    if (class_index(S, base) >= 0) {
        MethodRef mr;
        int bci = class_index(S, base);
        const AstClass *bc = S->classes[bci].decl;
        int base_has_outer = bc && bc->outer_name && !bc->is_static_nested;
        int ok = 0;
        if (base_has_outer && prep >= 1) {
            /* 父类自身是非 static 内部类：其构造器首参是父类的 this$0。
               匿名类自己的第 0 个合成参数就是同一个外层实例，先把外层实参
               拼回去按父类真实参数个数选构造器。 */
            AstExpr **bargs = malloc((size_t)(user_argc + 1) * sizeof(*bargs));
            if (!bargs) { fail_at(S, e->line, e->col, "out of memory"); return -1; }
            bargs[0] = e->u.new_object.args[0];
            for (int i = 0; i < user_argc; i++) bargs[i + 1] = uargs[i];
            ok = ctor_lookup(S, base, bargs, user_argc + 1, &mr);
            free(bargs);
        } else {
            ok = ctor_lookup(S, base, uargs, user_argc, &mr);
        }
        if (!ok) return 0;
        spn = mr.method->param_count;
        if (spn > 0 && mr.method->params[0].name &&
            strcmp(mr.method->params[0].name, "this$0") == 0)
            base_skip = 1;
        if (spn > base_skip) {
            sp = malloc((size_t)spn * sizeof(*sp));
            if (!sp) { fail_at(S, e->line, e->col, "out of memory"); return -1; }
            for (int i = 0; i < spn; i++) sp[i] = mr.method->params[i];
        }
    } else {
        char *desc = NULL;
        int pf = -1;
        AstTypeRef pe;
        const AstClass *saved_cls = S->cls;
        S->cls = ac;
        int cr = check_external_ctor_call(S, base, uargs, user_argc,
                                          e->line, e->col, 0, &desc, &pf, &pe,
                                          NULL);
        S->cls = saved_cls;
        if (cr != 0)
            return -1;
        AstMethod tmp;
        memset(&tmp, 0, sizeof(tmp));
        if (external_desc_to_ast_method(S, desc, 0, &tmp) == 0) {
            spn = tmp.param_count;
            if (spn > 0) {
                sp = malloc((size_t)spn * sizeof(*sp));
                if (!sp) { free(tmp.params); free(desc); fail_at(S, e->line, e->col, "out of memory"); return -1; }
                for (int i = 0; i < spn; i++) sp[i] = tmp.params[i];
            }
            free(tmp.params);
        }
        free(desc);
    }
    if (spn <= base_skip) { free(sp); return 0; }
    int append_n = spn - base_skip;
    AstParam *np = realloc(ctor->params, (size_t)(prep + append_n) * sizeof(*np));
    if (!np) { free(sp); fail_at(S, e->line, e->col, "out of memory"); return -1; }
    ctor->params = np;
    for (int i = 0; i < append_n; i++) {
        AstParam *p = &ctor->params[prep + i];
        memset(p, 0, sizeof(*p));
        char nb[32];
        snprintf(nb, sizeof(nb), "$super%d", i);
        p->name = dup_text(nb);
        p->type = sp[base_skip + i].type;
        if (!p->name) { free(sp); fail_at(S, ctor->line, ctor->col, "out of memory"); return -1; }
    }
    ctor->param_count = prep + append_n;
    for (int i = 0; i < ctor->body.count; i++) {
        AstStmt *st = &ctor->body.items[i];
        if (st->kind != AST_ST_CTOR_CALL || !st->is_super) continue;
        AstExpr **na = malloc((size_t)spn * sizeof(*na));
        if (!na) { free(sp); fail_at(S, e->line, e->col, "out of memory"); return -1; }
        for (int k = 0; k < spn; k++) {
            na[k] = ast_alloc_expr();
            if (!na[k]) { free(na); free(sp); fail_at(S, e->line, e->col, "out of memory"); return -1; }
            na[k]->kind = AST_EX_NAME;
            na[k]->line = e->line;
            na[k]->col = e->col;
            const char *pname = (k < base_skip)
                                    ? ctor->params[k].name
                                    : ctor->params[prep + (k - base_skip)].name;
            na[k]->u.name.name = dup_text(pname);
        }
        st->args = na;
        st->arg_count = spn;
        free(st->ctor_desc);
        st->ctor_desc = NULL;
        break;
    }
    free(sp);
    return 1;
}

static int sema_dotted_binary_class(Sema *S, const char *dotted,
                                    char *out, size_t cap);
static int find_static_import_ext_owner(Sema *S, AstExpr *e,
                                        char *ownerbuf, size_t cap) {
    if (!S || !S->program || !e || !e->u.call.name) return 0;
    for (int imi = 0; imi < S->program->import_count; imi++) {
        const AstImport *im = &S->program->imports[imi];
        if (!im || !im->is_static || !im->name) continue;
        char dotted[512];
        if (!im->is_wildcard) {
            const char *ld = strrchr(im->name, '.');
            if (!ld || strcmp(ld + 1, e->u.call.name) != 0) continue;
            size_t n = (size_t)(ld - im->name);
            if (n >= sizeof(dotted)) continue;
            memcpy(dotted, im->name, n);
            dotted[n] = 0;
        } else {
            snprintf(dotted, sizeof(dotted), "%s", im->name);
        }
        if (!sema_dotted_binary_class(S, dotted, ownerbuf, cap)) continue;
        if (class_index(S, ownerbuf) >= 0) continue;
        if (!cp_has_class(S->classpath, ownerbuf)) continue;
        return 1;
    }
    return 0;
}

/* 带目标类型的未定型外部实例调用（如 Stream.collect(Collectors.toCollection(...))
   作为返回值）：先按目标类型绑定方法返回变量，再把目标类型传给嵌套实参，
   避免类型变量未定向时把实参提前误判为不兼容。返回 1=已定型，0=不适用，-1=失败。 */
static int try_external_instance_call_with_expected(Sema *S, AstExpr *e,
                                                    AstTypeRef expected) {
    if (!S || !e || e->kind != AST_EX_CALL || !e->u.call.name ||
        e->u.call.desc)
        return 0;
    if (e->u.call.receiver && e->u.call.receiver->kind == AST_EX_IFACE_SUPER)
        return 0;
    int is_static = 0;
    const char *ext_owner = NULL;
    AstTypeRef rt;
    memset(&rt, 0, sizeof(rt));
    rt.kind = AST_TY_VOID;
    if (e->u.call.receiver) {
        AstExpr *recv = e->u.call.receiver;
        int can_retry = recv->kind == AST_EX_CALL && !recv->u.call.desc &&
                        expected.kind == AST_TY_OBJECT;
        if (can_retry) sema_trial_suppress++;
        rt = type_of(S, recv);
        if (can_retry) sema_trial_suppress--;
        if (S->failed && can_retry) {
            S->failed = 0;
            rt = type_of_expected(S, recv, expected);
        }
        if (S->failed || rt.kind == AST_TY_VOID) return S->failed ? -1 : 0;
        if (rt.kind == AST_TY_STRING)
            ext_owner = "java/lang/String";
        else if (rt.kind == AST_TY_OBJECT && rt.cls &&
                 class_index(S, rt.cls) < 0)
            ext_owner = rt.cls;
        if (!ext_owner) return 0;
    } else if (e->u.call.owner) {
        if (class_index(S, e->u.call.owner) >= 0) return 0;
        ext_owner = e->u.call.owner;
        is_static = 1;
    } else if (e->u.call.name) {
        char imp_owner[512];
        if (!find_static_import_ext_owner(S, e, imp_owner,
                                          sizeof(imp_owner)))
            return 0;
        ext_owner = imp_owner;
        is_static = 1;
    } else {
        return 0;
    }
    if (prepare_call_arg_types(S, e->u.call.args,
                               e->u.call.arg_count) != 0)
        return -1;
    ExternalMethodHit hit;
    if (is_static) {
        if (resolve_external_static_method(S, ext_owner, e->u.call.name,
                                           e->u.call.args,
                                           e->u.call.arg_count, &hit) != 0)
            return 0;
    } else {
        if (resolve_external_instance_method(S, ext_owner, e->u.call.name,
                                             e->u.call.args,
                                             e->u.call.arg_count, &hit) != 0)
            return 0;
        if (hit.is_static) {
            external_method_hit_free(&hit);
            fail_at(S, e->line, e->col, "static method called on instance");
            return -1;
        }
    }
    char what[192];
    snprintf(what, sizeof(what), "%s()", e->u.call.name);
    if (access_check(S, hit.access, hit.decl_owner, what,
                     e->line, e->col) != 0) {
        external_method_hit_free(&hit);
        return -1;
    }
    AstMethod tmp;
    if (external_desc_to_ast_method(S, hit.desc, hit.flags, &tmp) != 0) {
        external_method_hit_free(&hit);
        return 0;
    }
    ExtTypeMap emap;
    if (!ext_generic_expected_map(S, &hit, ext_owner,
                                  is_static ? NULL : rt.sig, expected,
                                  &emap, e->u.call.args,
                                  e->u.call.arg_count)) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return 0;
    }
    ext_generic_apply_method_ex(S, &hit, ext_owner,
                                is_static ? NULL : rt.sig,
                                e->u.call.args, e->u.call.arg_count,
                                &tmp, &emap);
    if (check_call_args(S, e, &tmp) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    ext_generic_infer_poly_returns(S, &hit, ext_owner,
                                   is_static ? NULL : rt.sig,
                                   e->u.call.args, e->u.call.arg_count,
                                   &tmp);
    if (check_checked_exception_names(S, hit.throws_names,
                                      hit.throws_count,
                                      e->line, e->col) != 0) {
        free(tmp.params);
        external_method_hit_free(&hit);
        return -1;
    }
    call_set_varargs_pack(S, e, &tmp);
    e->ty = tmp.return_type;
    free(tmp.params);
    e->u.call.decl_owner = dup_text(hit.decl_owner ? hit.decl_owner
                                                   : ext_owner);
    if (!e->u.call.decl_owner) {
        external_method_hit_free(&hit);
        fail_at(S, e->line, e->col, "out of memory");
        return -1;
    }
    e->u.call.desc = hit.desc;
    if (is_static) {
        e->u.call.invoke_kind = AST_CALL_STATIC;
        e->u.call.owner_iface = hit.is_interface_owner;
    } else {
        int invoke_iface = hit.receiver_is_interface;
        int invoke_super = e->u.call.receiver->kind == AST_EX_SUPER;
        if (invoke_iface) e->u.call.invoke_kind = AST_CALL_INTERFACE;
        else if (invoke_super) e->u.call.invoke_kind = AST_CALL_SPECIAL;
        else e->u.call.invoke_kind = AST_CALL_VIRTUAL;
        e->u.call.owner_iface = invoke_iface;
    }
    /* desc 已转移给调用节点，其余字段释放。 */
    free(hit.decl_owner);
    for (int ti = 0; ti < hit.throws_count; ti++)
        free(hit.throws_names[ti]);
    free(hit.throws_names);
    return 1;
}

static AstTypeRef type_of_expected_node(Sema *S, AstExpr *e, AstTypeRef expected);

static AstTypeRef type_of_expected(Sema *S, AstExpr *e, AstTypeRef expected) {
    const char *saved = S ? S->explicit_method_type_args : NULL;
    if (S)
        S->explicit_method_type_args =
            (e && e->kind == AST_EX_CALL) ? e->u.call.type_args : NULL;
    AstTypeRef got = type_of_expected_node(S, e, expected);
    if (S) S->explicit_method_type_args = saved;
    return got;
}

static AstTypeRef type_of_expected_node(Sema *S, AstExpr *e, AstTypeRef expected) {
    if (!e || S->failed) return ast_ty_builtin(AST_TY_VOID);
    if (e->kind == AST_EX_LAMBDA) return type_lambda(S, e, expected);
    if (e->kind == AST_EX_METHOD_REF) return type_method_ref(S, e, expected);
    if (e->kind == AST_EX_COND && expected.kind != AST_TY_VOID)
        return type_of_poly_cond(S, e, expected);
    if (e->kind == AST_EX_ARRAY_INIT)
        return type_array_init(S, e, expected);
    if (e->kind == AST_EX_NEW_OBJECT && expected.kind == AST_TY_OBJECT &&
        expected.cls && e->u.new_object.type_args &&
        e->u.new_object.type_args[0] == '\0') {
        char ebuf[1024];
        const char *esig = (expected.sig && expected.sig[0])
                               ? expected.sig : NULL;
        if (!esig && build_type_sig(S, &expected, NULL, 0, ebuf,
                                    sizeof(ebuf)) && ebuf[0])
            esig = ebuf;
        const char *prev_d = S->diamond_expected_sig;
        if (esig && e->u.new_object.cls)
            S->diamond_expected_sig = esig;
        AstTypeRef got = type_of(S, e);
        S->diamond_expected_sig = prev_d;
        if (S->failed) return got;
        if (!ty_assignable(S, expected, got))
            return refine_target_type(S, &e, got, expected);
        return got;
    }
    if (e->kind == AST_EX_CALL && expected.kind != AST_TY_VOID) {
        if (!e->u.call.desc &&
            (e->u.call.receiver || e->u.call.owner || e->u.call.name)) {
            /* 目标类型推断若让实参与特化后的形参不兼容，回退到按实参推断。
               例如 (ServletRequestAttributes) Objects.requireNonNull(attrs)：
               实参类型是 RequestAttributes，不能把 T 强行定成子类型。 */
            sema_trial_suppress++;
            int er = try_external_instance_call_with_expected(S, e, expected);
            sema_trial_suppress--;
            if (er < 0 || S->failed) {
                S->failed = 0;
                er = 0;
            }
            if (er > 0) return e->ty;
        }
        if (e->u.call.desc && e->u.call.invoke_kind == 0) {
            AstTypeRef nt;
            if (retype_external_call_with_expected(S, e, expected, &nt) &&
                nt.kind != AST_TY_VOID) {
                e->ty = nt;
                return nt;
            }
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
        }
        AstTypeRef got = type_of(S, e);
        if (S->failed) return got;
        if (e->u.call.name && strcmp(e->u.call.name, "getClass") == 0 &&
            e->u.call.arg_count == 0)
            return got;
        AstTypeRef nt;
        if (retype_external_call_with_expected(S, e, expected, &nt) &&
            nt.kind != AST_TY_VOID) {
            e->ty = nt;
            return nt;
        }
        return got;
    }
    return type_of(S, e);
}

/* 外部类是否枚举（classfile ACC_ENUM）。 */
static int is_enum_class_name(Sema *S, const char *cls) {
    if (!cls) return 0;
    int ci = class_index(S, cls);
    if (ci >= 0) return S->classes[ci].decl && S->classes[ci].decl->is_enum;
    /* Symtab 缓存：外部类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(cls, S->classpath);
    if (!cf) return 0;
    return (cf->access_flags & 0x4000u) != 0;
}

static int enum_constant_ordinal(Sema *S, const char *cls, const char *name,
                                 int *out) {
    if (!cls || !name) return 0;
    int ci = class_index(S, cls);
    if (ci >= 0) {
        const AstClass *decl = S->classes[ci].decl;
        if (!decl) return 0;
        int ord = 0;
        for (int i = 0; i < decl->field_count; i++) {
            if (!decl->fields[i].is_enum_constant) continue;
            if (decl->fields[i].name && strcmp(decl->fields[i].name, name) == 0) {
                *out = ord;
                return 1;
            }
            ord++;
        }
        return 0;
    }
    /* Symtab 缓存：外部枚举类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(cls, S->classpath);
    if (!cf) return 0;
    int ord = 0, ok = 0;
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        const FieldInfo *fi = &cf->fields[i];
        if (!(fi->access_flags & 0x4000u)) continue;
        const char *fn = cf_utf8(cf, fi->name_index);
        if (fn && strcmp(fn, name) == 0) {
            *out = ord;
            ok = 1;
            break;
        }
        ord++;
    }
    return ok;
}

/* 枚举 switch：选择器改为 ordinal() 调用，case 标签改为 int 序号常量。 */
static int rewrite_enum_switch(Sema *S, AstStmt *sw, AstTypeRef st,
                               int is_switch_expr) {
    if (!sw || sw->kind != AST_ST_SWITCH) return 0;
    if (st.kind != AST_TY_OBJECT || !st.cls) return 0;
    if (!is_enum_class_name(S, st.cls)) return 0;
    const char *ecls = st.cls;
    int has_default = 0;
    for (int i = 0; i < sw->case_count; i++) {
        AstSwitchCase *c = &sw->cases[i];
        if (c->is_default) {
            has_default = 1;
            continue;
        }
        if (c->is_pattern) continue;
        int nlab = (c->label_count > 0 && c->labels) ? c->label_count : 1;
        for (int k = 0; k < nlab; k++) {
            AstExpr *label = (c->label_count > 0 && c->labels)
                                 ? c->labels[k] : c->label;
            if (!label) continue;
            const char *cname = NULL;
            if (label->kind == AST_EX_NAME && label->u.name.name)
                cname = label->u.name.name;
            else if (label->kind == AST_EX_FIELD && label->u.field.name)
                cname = label->u.field.name;
            int ord = 0;
            if (!cname || !enum_constant_ordinal(S, ecls, cname, &ord)) {
                fail_at(S, label->line, label->col,
                        "case label must be an enum constant");
                return -1;
            }
            label->kind = AST_EX_INT;
            label->u.int_value = ord;
            label->ty = ast_ty_builtin(AST_TY_INT);
        }
    }
    /* 穷尽枚举 switch 表达式原本没有 default：重写为 int 后补一个不可达的
     * default 臂（复制首个臂），保证字节码所有路径都给结果槽赋值。 */
    if (is_switch_expr && !has_default && sw->case_count > 0) {
        AstSwitchCase *nc = realloc(sw->cases,
                                    (size_t)(sw->case_count + 1) *
                                        sizeof(AstSwitchCase));
        if (!nc) {
            fail_at(S, sw->line, sw->col, "out of memory");
            return -1;
        }
        sw->cases = nc;
        /* realloc 后旧指针失效，必须从新数组重新取首个臂。 */
        AstSwitchCase *src = &sw->cases[0];
        AstSwitchCase *d = &sw->cases[sw->case_count];
        memset(d, 0, sizeof(*d));
        d->is_default = 1;
        d->arrow = src->arrow;
        d->line = sw->line;
        d->col = sw->col;
        if (src->body.count > 0) {
            d->body.items = malloc((size_t)src->body.count *
                                   sizeof(AstStmt));
            if (!d->body.items) {
                fail_at(S, sw->line, sw->col, "out of memory");
                return -1;
            }
            memcpy(d->body.items, src->body.items,
                   (size_t)src->body.count * sizeof(AstStmt));
            d->body.count = src->body.count;
        }
        sw->case_count++;
    }
    AstExpr *old = sw->expr;
    AstExpr *call = ast_alloc_expr();
    if (!call) {
        fail_at(S, sw->line, sw->col, "out of memory");
        return -1;
    }
    call->kind = AST_EX_CALL;
    call->line = sw->expr ? sw->expr->line : sw->line;
    call->col = sw->expr ? sw->expr->col : sw->col;
    call->ty = ast_ty_builtin(AST_TY_INT);
    call->u.call.owner = dup_text("java/lang/Enum");
    call->u.call.decl_owner = dup_text("java/lang/Enum");
    call->u.call.name = dup_text("ordinal");
    call->u.call.desc = dup_text("()I");
    call->u.call.receiver = old;
    call->u.call.args = NULL;
    call->u.call.arg_count = 0;
    call->u.call.invoke_kind = AST_CALL_VIRTUAL;
    call->u.call.owner_iface = 0;
    call->u.call.varargs_pack_from = -1;
    call->u.call.varargs_elem = ast_ty_builtin(AST_TY_VOID);
    if (!call->u.call.owner || !call->u.call.decl_owner ||
        !call->u.call.name || !call->u.call.desc) {
        fail_at(S, sw->line, sw->col, "out of memory");
        return -1;
    }
    sw->expr = call;
    return 1;
}

/* String switch（仅 case ... -> 语句形式）脱糖为等价 if/else 链：
   先把选择器求值一次存入合成局部变量，再用 equals 逐个匹配标签。 */
static int rewrite_string_switch_arrow(Sema *S, AstStmt *sw, AstTypeRef st) {
    if (!sw || sw->kind != AST_ST_SWITCH || st.kind != AST_TY_STRING) return 0;
    for (int i = 0; i < sw->case_count; i++) {
        if (!sw->cases[i].arrow) return 0;
    }
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "$switch_str_%d", sw->line);
    while (locals_find(&S->locals, tmp) >= 0) {
        size_t n = strlen(tmp);
        if (n + 1 >= sizeof(tmp)) return -1;
        tmp[n] = '_';
        tmp[n + 1] = 0;
    }

    AstStmt *decl = calloc(1, sizeof(*decl));
    if (!decl) {
        fail_at(S, sw->line, sw->col, "out of memory");
        return -1;
    }
    decl->kind = AST_ST_DECL;
    decl->line = sw->line;
    decl->col = sw->col;
    decl->type = st;
    decl->name = dup_text(tmp);
    decl->expr = sw->expr;
    if (!decl->name) {
        free(decl);
        fail_at(S, sw->line, sw->col, "out of memory");
        return -1;
    }

    AstBlock tail;
    memset(&tail, 0, sizeof(tail));
    int default_idx = -1;
    for (int i = 0; i < sw->case_count; i++) {
        if (sw->cases[i].is_default) { default_idx = i; break; }
    }
    if (default_idx >= 0) tail = sw->cases[default_idx].body;

    for (int i = sw->case_count - 1; i >= 0; i--) {
        AstSwitchCase *c = &sw->cases[i];
        if (c->is_default) continue;
        int nlab = c->label_count > 0 ? c->label_count : 1;
        AstExpr *cond = NULL;
        for (int k = 0; k < nlab; k++) {
            AstExpr *lab = (c->label_count > 0 && c->labels)
                               ? c->labels[k] : c->label;
            if (!lab) continue;
            AstExpr *recv = ast_alloc_expr();
            AstExpr *call = ast_alloc_expr();
            AstExpr **args = calloc(1, sizeof(AstExpr *));
            if (!recv || !call || !args) {
                free(recv); free(call); free(args);
                fail_at(S, sw->line, sw->col, "out of memory");
                return -1;
            }
            recv->kind = AST_EX_NAME;
            recv->line = sw->line;
            recv->col = sw->col;
            recv->u.name.name = dup_text(tmp);
            recv->ty = st;
            call->kind = AST_EX_CALL;
            call->line = lab->line;
            call->col = lab->col;
            call->u.call.name = dup_text("equals");
            call->u.call.receiver = recv;
            args[0] = lab;
            call->u.call.args = args;
            call->u.call.arg_count = 1;
            call->u.call.varargs_pack_from = -1;
            call->u.call.varargs_elem = ast_ty_builtin(AST_TY_VOID);
            call->ty = ast_ty_builtin(AST_TY_BOOL);
            if (!recv->u.name.name || !call->u.call.name) {
                fail_at(S, sw->line, sw->col, "out of memory");
                return -1;
            }
            if (!cond) {
                cond = call;
            } else {
                AstExpr *or_e = ast_alloc_expr();
                if (!or_e) {
                    fail_at(S, sw->line, sw->col, "out of memory");
                    return -1;
                }
                or_e->kind = AST_EX_LOGIC;
                or_e->line = sw->line;
                or_e->col = sw->col;
                or_e->u.logic.op = AST_LOGI_OR;
                or_e->u.logic.lhs = cond;
                or_e->u.logic.rhs = call;
                or_e->ty = ast_ty_builtin(AST_TY_BOOL);
                cond = or_e;
            }
        }
        if (!cond) continue;
        AstStmt *ifs = calloc(1, sizeof(*ifs));
        if (!ifs) {
            fail_at(S, sw->line, sw->col, "out of memory");
            return -1;
        }
        ifs->kind = AST_ST_IF;
        ifs->line = c->line ? c->line : sw->line;
        ifs->col = c->col ? c->col : sw->col;
        ifs->expr = cond;
        ifs->then_block = c->body;
        ifs->else_block = tail;
        AstBlock next;
        memset(&next, 0, sizeof(next));
        next.items = calloc(1, sizeof(AstStmt));
        if (!next.items) {
            free(ifs);
            fail_at(S, sw->line, sw->col, "out of memory");
            return -1;
        }
        next.items[0] = *ifs;
        next.count = 1;
        free(ifs);
        tail = next;
    }

    AstBlock out;
    memset(&out, 0, sizeof(out));
    out.count = 1 + tail.count;
    out.items = calloc((size_t)out.count, sizeof(AstStmt));
    if (!out.items) {
        fail_at(S, sw->line, sw->col, "out of memory");
        return -1;
    }
    out.items[0] = *decl;
    free(decl);
    for (int i = 0; i < tail.count; i++) out.items[1 + i] = tail.items[i];
    free(tail.items);

    sw->cases = NULL;
    sw->case_count = 0;
    sw->expr = NULL;
    sw->kind = AST_ST_BLOCK;
    sw->then_block = out;
    return 1;
}

static int sig_formal_bounds(const char *gs, const char *var,
                             char out[][256], int max) {
    int found = 0;
    if (!gs || gs[0] != '<' || !var) return 0;
    const char *p = gs + 1;
    while (*p && *p != '>') {
        const char *ns = p;
        while (*p && *p != ':' && *p != '>') p++;
        size_t nl = (size_t)(p - ns);
        int match = strlen(var) == nl && strncmp(ns, var, nl) == 0;
        if (*p != ':') break;
        while (*p == ':') {
            p++;
            const char *b = p;
            const char *next = generic_sig_skip_type(p);
            if (match && *b == 'L') {
                const char *be = b + 1;
                while (*be && *be != ';' && *be != '<') be++;
                size_t bl = (size_t)(be - (b + 1));
                if (bl > 0 && bl < 255 && found < max) {
                    memcpy(out[found], b + 1, bl);
                    out[found][bl] = 0;
                    found++;
                }
            }
            if (!next || next <= p) return found;
            p = next;
            if (*p != ':') break;
        }
        if (*p == '>') break;
    }
    return found;
}

static int class_or_ext_has_method(Sema *S, const char *cls, const char *name,
                                   int argc) {
    if (!cls || !name) return 0;
    int ci = class_index(S, cls);
    if (ci >= 0) {
        const AstClass *cl = S->classes[ci].decl;
        if (!cl) return 0;
        for (int i = 0; i < cl->method_count; i++) {
            if (cl->methods[i].name && strcmp(cl->methods[i].name, name) == 0 &&
                cl->methods[i].param_count == argc)
                return 1;
        }
        return 0;
    }
    /* Symtab 缓存：外部类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(cls, S->classpath);
    if (!cf) return 0;
    int ok = 0;
    for (uint16_t i = 0; i < cf->methods_count; i++) {
        const char *mn = cf_utf8(cf, cf->methods[i].name_index);
        const char *ds = cf_utf8(cf, cf->methods[i].desc_index);
        if (mn && ds && strcmp(mn, name) == 0 && desc_param_count(ds) == argc) {
            ok = 1;
            break;
        }
    }
    return ok;
}

/* 交集上界类型变量（T extends Number & Comparable<T>）的接收者方法调用：
   擦除后的首上界没有该方法时，改在其余上界接口上查找。 */
static AstTypeRef type_var_bound_receiver(Sema *S, AstTypeRef rt,
                                          const char *name, int argc) {
    if (!S || rt.kind != AST_TY_OBJECT || !rt.sig || rt.sig[0] != 'T')
        return rt;
    char var[64];
    size_t vl = 0;
    for (const char *q = rt.sig + 1; *q && *q != ';' && vl + 1 < sizeof(var); q++)
        var[vl++] = *q;
    var[vl] = 0;
    if (!var[0]) return rt;
    char bounds[16][256];
    int bn = 0;
    if (S->method && S->method->generic_sig)
        bn = sig_formal_bounds(S->method->generic_sig, var, bounds, 16);
    if (bn == 0 && S->cls && S->cls->generic_sig)
        bn = sig_formal_bounds(S->cls->generic_sig, var, bounds, 16);
    for (int i = 0; i < bn; i++) {
        if (rt.cls && strcmp(bounds[i], rt.cls) == 0) continue;
        if (class_or_ext_has_method(S, bounds[i], name, argc)) {
            if (getenv("CSGC_DEBUG_ARGS"))
                fprintf(stderr, "TVBOUND var=%s cls=%s -> %s method=%s\n",
                        var, rt.cls ? rt.cls : "-", bounds[i], name);
            return ast_ty_object(sema_intern(S, bounds[i]));
        }
    }
    return rt;
}

/* 把点分类型名转成二进制名：按包/嵌套类边界逐段尝试 cp 中存在的写法。 */
static int sema_dotted_binary_class(Sema *S, const char *dotted,
                                    char *out, size_t cap) {
    if (!S || !dotted || !dotted[0]) return 0;
    const char *segs[64];
    int ns = 0;
    const char *p = dotted;
    while (*p && ns < 64) {
        segs[ns++] = p;
        const char *d = strchr(p, '.');
        if (!d) break;
        p = d + 1;
    }
    if (ns == 0) return 0;
    for (int pkg = ns; pkg >= 1; pkg--) {
        char buf[512];
        size_t k = 0;
        int ok = 1;
        for (int i = 0; i < ns; i++) {
            const char *s = segs[i];
            size_t len = (i + 1 < ns) ? (size_t)(segs[i + 1] - s - 1) : strlen(s);
            char join = (i + 1 < pkg) ? '/' : (i + 1 < ns ? '$' : 0);
            if (k + len + 2 >= sizeof(buf)) { ok = 0; break; }
            memcpy(buf + k, s, len);
            k += len;
            if (join) buf[k++] = join;
        }
        if (!ok) continue;
        buf[k] = 0;
        if (class_index(S, buf) >= 0 ||
            cp_has_class(S->classpath, buf)) {
            if (cap) snprintf(out, cap, "%s", buf);
            return 1;
        }
    }
    return 0;
}

/* 复制已解析的 ++/-- 左值，供包装类型拆箱读取。对象表达式与原左值共享，
   仅用于 this.field 这类无副作用接收者；简单名会复制名字与字段标记。 */
static AstExpr *copy_incdec_read(AstExpr *target) {
    if (!target) return NULL;
    AstExpr *n = ast_alloc_expr();
    if (!n) return NULL;
    n->line = target->line;
    n->col = target->col;
    n->ty = target->ty;
    if (target->kind == AST_EX_NAME) {
        n->kind = AST_EX_NAME;
        n->u.name.name = target->u.name.name ? dup_text(target->u.name.name) : NULL;
        n->u.name.is_field = target->u.name.is_field;
        n->u.name.owner = target->u.name.owner ? dup_text(target->u.name.owner) : NULL;
        if ((target->u.name.name && !n->u.name.name) ||
            (target->u.name.owner && !n->u.name.owner))
            return NULL;
        return n;
    }
    if (target->kind == AST_EX_FIELD) {
        n->kind = AST_EX_FIELD;
        n->u.field.object = target->u.field.object;
        n->u.field.name = target->u.field.name ? dup_text(target->u.field.name) : NULL;
        n->u.field.decl_owner = target->u.field.decl_owner
                                    ? dup_text(target->u.field.decl_owner) : NULL;
        n->u.field.desc = target->u.field.desc ? dup_text(target->u.field.desc) : NULL;
        n->u.field.is_static = target->u.field.is_static;
        n->u.field.via_instance = target->u.field.via_instance;
        if (target->u.field.name && !n->u.field.name) return NULL;
        return n;
    }
    return NULL;
}

/* 包装数值类型的 ++/-- 按 JLS 15.14.2 脱糖为：拆箱、加减 1、再装箱写回。
   例如 Long lineNum; lineNum++; 不能按原始 long 的 iinc 直接生成。 */
static AstTypeRef rewrite_boxed_incdec(Sema *S, AstExpr *e, AstExpr *target,
                                      AstTypeRef box, AstTypeRef prim) {
    AstExpr *read = copy_incdec_read(target);
    AstExpr *one = ast_alloc_expr();
    AstExpr *bin = ast_alloc_expr();
    if (!read || !one || !bin) {
        fail_at(S, e->line, e->col, "out of memory");
        return ast_ty_builtin(AST_TY_VOID);
    }
    one->kind = AST_EX_INT;
    one->line = e->line;
    one->col = e->col;
    one->u.int_value = 1;
    one->ty = ast_ty_builtin(AST_TY_INT);
    if (adapt_unbox_expr(S, &read, prim) != 0) {
        fail_at(S, e->line, e->col, "out of memory");
        return ast_ty_builtin(AST_TY_VOID);
    }
    bin->kind = AST_EX_BIN;
    bin->line = e->line;
    bin->col = e->col;
    bin->u.bin.op = e->u.incdec.delta < 0 ? AST_OP_SUB : AST_OP_ADD;
    bin->u.bin.lhs = read;
    bin->u.bin.rhs = one;
    AstTypeRef sum = type_of(S, bin);
    if (S->failed) return sum;
    if (adapt_assignment_expr(S, &bin, box, 1) != 0) {
        fail_at(S, e->line, e->col, "assignment type mismatch");
        return ast_ty_builtin(AST_TY_VOID);
    }
    e->kind = AST_EX_ASSIGN;
    e->u.assign.lhs = target;
    e->u.assign.rhs = bin;
    e->u.assign.compound = 0;
    e->u.assign.op = AST_OP_ADD;
    e->u.assign.compound_type = ast_ty_builtin(AST_TY_VOID);
    e->ty = box;
    (void)sum;
    return box;
}

static AstTypeRef type_of_node(Sema *S, AstExpr *e);

static AstTypeRef type_of(Sema *S, AstExpr *e) {
    const char *saved = S ? S->explicit_method_type_args : NULL;
    if (S)
        S->explicit_method_type_args =
            (e && e->kind == AST_EX_CALL) ? e->u.call.type_args : NULL;
    AstTypeRef got = type_of_node(S, e);
    if (S) S->explicit_method_type_args = saved;
    return got;
}

static AstTypeRef type_of_node(Sema *S, AstExpr *e) {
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
            const char *diamond_sig = NULL;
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
                char viewbuf[1024];
                const char *view_sig = NULL;
                if (e->u.new_object.type_args &&
                    e->u.new_object.type_args[0]) {
                    AstTypeRef vt;
                    memset(&vt, 0, sizeof(vt));
                    vt.kind = AST_TY_OBJECT;
                    vt.cls = cls;
                    vt.type_args = e->u.new_object.type_args;
                    if (build_type_sig(S, &vt, NULL, 0, viewbuf,
                                       sizeof(viewbuf)) &&
                        viewbuf[0])
                        view_sig = viewbuf;
                } else if (S->diamond_expected_sig &&
                           S->diamond_expected_sig[0]) {
                    char eraw[256];
                    const char *eab = NULL, *eae = NULL;
                    if (generic_sig_class_parts(S->diamond_expected_sig, eraw,
                                                sizeof(eraw), &eab, &eae,
                                                NULL)) {
                        if (strcmp(eraw, cls) == 0) {
                            view_sig = S->diamond_expected_sig;
                        } else if (eab && eae && eab < eae) {
                            /* 目标类型可能是父类/接口（如 Map<K,V> / new EnumMap<>(...)），
                               按形参个数对应取其实参构造本类视图签名。 */
                            int nargs = 0;
                            const char *ap = eab;
                            while (ap < eae) {
                                const char *nx = generic_arg_skip(ap);
                                if (!nx || nx <= ap || nx > eae) {
                                    nargs = -1;
                                    break;
                                }
                                nargs++;
                                ap = nx;
                                if (ap < eae && *ap == ',') ap++;
                            }
                            ExtTypeMap fm;
                            memset(&fm, 0, sizeof(fm));
                            int nf = ext_generic_formal_names(S, cls, &fm);
                            if (nargs > 0 && nargs == nf) {
                                size_t alen = (size_t)(eae - eab);
                                int ns = snprintf(viewbuf, sizeof(viewbuf),
                                                  "L%s<", cls);
                                if (ns > 0 &&
                                    (size_t)ns + alen + 3 < sizeof(viewbuf)) {
                                    memcpy(viewbuf + ns, eab, alen);
                                    memcpy(viewbuf + ns + alen, ">;", 3);
                                    view_sig = viewbuf;
                                }
                            }
                        }
                    }
                }
                if (check_external_ctor_call(S, cls,
                                             e->u.new_object.args,
                                             e->u.new_object.arg_count,
                                             e->line, e->col, 1, &desc,
                                             &pack_from, &pack_elem,
                                             view_sig) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.new_object.desc = desc;
                e->u.new_object.varargs_pack_from = pack_from;
                e->u.new_object.varargs_elem = pack_elem;
                /* 外部类 diamond：new LinkedHashSet<>(collection) 等需从
                   构造器签名与实参反推类类型变量，写入 e->ty.sig 供目标类型
                   兼容检查/后续调用使用。 */
                if (e->u.new_object.type_args &&
                    e->u.new_object.type_args[0] == '\0' &&
                    e->u.new_object.arg_count > 0) {
                    /* Symtab 缓存：外部类至多解析一次 */
                    const ClassFile *dcf = symtab_external_cf(cls, S->classpath);
                    if (dcf) {
                        const char *csig = NULL;
                        for (uint16_t mi = 0; mi < dcf->methods_count; mi++) {
                            const MethodInfo *m = &dcf->methods[mi];
                            const char *mn = cf_utf8(dcf, m->name_index);
                            const char *md = cf_utf8(dcf, m->desc_index);
                            if (mn && md && strcmp(mn, "<init>") == 0 &&
                                strcmp(md, desc) == 0 && m->signature_index) {
                                csig = cf_utf8(dcf, m->signature_index);
                                break;
                            }
                        }
                        ExtTypeMap formals;
                        memset(&formals, 0, sizeof(formals));
                        if (csig &&
                            ext_generic_formal_names(S, cls, &formals) > 0) {
                            ExtTypeMap amap = formals;
                            for (int fi = 0; fi < amap.count; fi++)
                                amap.items[fi].resolved = 0;
                            ExtTypeMap caller_map;
                            infer_local_erasure_map(S, &caller_map);
                            const char *sp = generic_sig_skip_formals(csig);
                            if (*sp == '(') sp++;
                            int ai = 0;
                            while (*sp && *sp != ')' &&
                                   ai < e->u.new_object.arg_count) {
                                const char *se = generic_sig_skip_type(sp);
                                AstExpr *a = e->u.new_object.args[ai];
                                if (a && !is_poly_expr(a) &&
                                    a->ty.kind && a->ty.kind != AST_TY_VOID) {
                                    char abuf[1024];
                                    const char *asig =
                                        (a->ty.sig && a->ty.sig[0]) ? a->ty.sig
                                        : NULL;
                                    if (!asig &&
                                        build_type_sig(S, &a->ty, NULL, 0,
                                                       abuf, sizeof(abuf)) &&
                                        abuf[0])
                                        asig = abuf;
                                    if (asig)
                                        infer_match_seg(
                                            S, sp, se, asig,
                                            asig + strlen(asig), NULL, &amap,
                                            &caller_map, 0);
                                }
                                sp = se;
                                ai++;
                            }
                            int all_ok = formals.count > 0;
                            for (int fi = 0; fi < formals.count; fi++)
                                if (!ext_map_find(&amap, formals.items[fi].name) ||
                                    ext_map_find(&amap, formals.items[fi].name)
                                            ->resolved != 1)
                                    all_ok = 0;
                            if (all_ok) {
                                char gbuf[1024];
                                size_t used = 0;
                                int nw = snprintf(gbuf, sizeof(gbuf), "L%s<",
                                                  cls);
                                if (nw > 0 && (size_t)nw < sizeof(gbuf)) {
                                    used = (size_t)nw;
                                    for (int fi = 0; fi < formals.count; fi++) {
                                        const ExtTypeVar *tv = ext_map_find(
                                            &amap, formals.items[fi].name);
                                        char tbuf[512];
                                        const char *ts =
                                            (tv->type.sig && tv->type.sig[0])
                                                ? tv->type.sig
                                                : NULL;
                                        if (!ts &&
                                            build_type_sig(S, &tv->type, NULL,
                                                           0, tbuf,
                                                           sizeof(tbuf)) &&
                                            tbuf[0])
                                            ts = tbuf;
                                        if (!ts ||
                                            used + strlen(ts) + 4 >=
                                                sizeof(gbuf)) {
                                            all_ok = 0;
                                            break;
                                        }
                                        strcpy(gbuf + used, ts);
                                        used += strlen(ts);
                                    }
                                    if (all_ok && used + 2 < sizeof(gbuf)) {
                                        gbuf[used++] = '>';
                                        gbuf[used++] = ';';
                                        gbuf[used] = 0;
                                        diamond_sig = sema_intern(S, gbuf);
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                if (e->u.new_object.is_anonymous) {
                    int pr = patch_anon_ctor(S, e, cls);
                    if (pr < 0 || S->failed) return ast_ty_builtin(AST_TY_VOID);
                }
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
                const AstMethod *use_method = mr.method;
                AstMethod inst_method;
                memset(&inst_method, 0, sizeof(inst_method));
                int has_inst = 0;
                if (e->u.new_object.type_args &&
                    e->u.new_object.type_args[0] == '\0' &&
                    mr.owner && mr.owner->type_params &&
                    mr.owner->type_params[0] && mr.method->generic_sig) {
                    if (local_generic_apply_ctor(
                            S, mr.owner, e->u.new_object.args,
                            e->u.new_object.arg_count, mr.method,
                            &inst_method) == 0) {
                        use_method = &inst_method;
                        has_inst = 1;
                    }
                }
                if (check_args_against(S, e->u.new_object.args,
                                       e->u.new_object.arg_count, use_method,
                                       e->line, e->col) != 0) {
                    free(inst_method.params);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (check_ast_method_throws(S, mr.method, e->line, e->col) != 0) {
                    free(inst_method.params);
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->u.new_object.varargs_pack_from = varargs_pack_start(
                    S, mr.method, e->u.new_object.args,
                    e->u.new_object.arg_count, &e->u.new_object.varargs_elem);
                e->u.new_object.desc = build_ast_descriptor(S, mr.method);
                if (has_inst) free(inst_method.params);
                if (!e->u.new_object.desc) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }
            if (e->u.new_object.is_anonymous && e->u.new_object.anon_name) {
                int ai = find_anon_class_index(S, e->u.new_object.anon_name);
                if (ai >= 0 && S->classes[ai].decl && S->classes[ai].decl->name)
                    e->ty = ast_ty_object(S->classes[ai].decl->name);
                else if (e->u.new_object.anon_base)
                    e->ty = ast_ty_object(e->u.new_object.anon_base);
                else
                    e->ty = ast_ty_object(cls);
            } else {
                e->ty = ast_ty_object(cls);
                if (diamond_sig) e->ty.sig = diamond_sig;
                if (e->u.new_object.type_args && e->u.new_object.type_args[0]) {
                    e->ty.type_args = e->u.new_object.type_args;
                    char sbuf[1024];
                    /* new Foo<T>(...) 的显式类型实参按当前词法类的类型变量解析：
                       否则 build_type_sig 会把类型变量 T 写成类类型 LT;，导致
                       Iterator<T> <- Foo<T> 的父类视图检查把它们当成不同类型。 */
                    SemTypeVar tvars[128];
                    int tvn = S->cls ? sema_collect_class_vars(S, S->cls,
                                                               tvars, 128) : 0;
                    if (build_type_sig(S, &e->ty, tvars, tvn,
                                       sbuf, sizeof(sbuf)) && sbuf[0])
                        e->ty.sig = sema_intern(S, sbuf);
                }
            }
            return e->ty;
        }
        case AST_EX_SUPER:
            /* 绫诲瀷宸茬敱 resolve 濉ソ锛堢洿鎺ョ埗绫伙級 */
            return e->ty;
        case AST_EX_IFACE_SUPER:
            /* 绫诲瀷宸茬敱 resolve 濉ソ锛堢偣鍚嶇殑鎺ュ彛锛?*/
            return e->ty;
        case AST_EX_FIELD: {
            /* Type.NAME锛歳esolve 鏈熷凡瑙ｆ瀽鎴愰潤鎬佸瓧娈佃闂?*/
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
                    /* JLS 15.11.1：实例限定的静态字段访问合法，先求值接收者。 */
                    e->u.field.is_static = 1;
                    e->u.field.via_instance = 1;
                    e->ty = ext_generic_field_type(S, ot.cls, ot.sig, &fh);
                    free(e->u.field.decl_owner);
                    free(e->u.field.desc);
                    e->u.field.decl_owner = dup_text(fh.decl_owner);
                    e->u.field.desc = dup_text(fh.desc);
                    external_field_hit_free(&fh);
                    return e->ty;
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
                ExternalFieldHit efh;
                if (ot.kind == AST_TY_OBJECT && ot.cls &&
                    resolve_local_external_field(S, ot.cls, e->u.field.name,
                                                 &efh) == 0) {
                    if (efh.is_static) {
                        /* JLS 15.11.1：实例限定的静态字段访问合法，先求值接收者。 */
                        e->u.field.is_static = 1;
                        e->u.field.via_instance = 1;
                        e->ty = ext_generic_field_type(S, ot.cls, ot.sig, &efh);
                        free(e->u.field.decl_owner);
                        free(e->u.field.desc);
                        e->u.field.decl_owner = dup_text(efh.decl_owner);
                        e->u.field.desc = dup_text(efh.desc);
                        external_field_hit_free(&efh);
                        return e->ty;
                    }
                    e->ty = ext_generic_field_type(S, ot.cls, ot.sig, &efh);
                    free(e->u.field.decl_owner);
                    free(e->u.field.desc);
                    e->u.field.decl_owner = dup_text(efh.decl_owner);
                    e->u.field.desc = dup_text(efh.desc);
                    external_field_hit_free(&efh);
                    return e->ty;
                }
                char msg[160];
                snprintf(msg, sizeof(msg), "unknown instance field '%s'",
                         e->u.field.name ? e->u.field.name : "?");
                fail_at(S, e->line, e->col, msg);
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (fr.field->is_static) {
                /* JLS 15.11.1：实例限定的静态字段访问合法，先求值接收者。 */
                e->u.field.is_static = 1;
                e->u.field.via_instance = 1;
                e->ty = local_subst_decl_type(S, &fr.field->type, fr.owner,
                                              NULL, ot.sig, NULL);
                free(e->u.field.decl_owner);
                e->u.field.decl_owner = dup_text(fr.owner->name);
                return e->ty;
            }
            e->ty = local_subst_decl_type(S, &fr.field->type, fr.owner,
                                          NULL, ot.sig, NULL);
            e->u.field.decl_owner = dup_text(fr.owner->name);
            return e->ty;
        }
        case AST_EX_NAME: {
            if (e->u.name.is_field == 1 || e->u.name.is_field == 2) {
                FieldRef fr;
                /* 静态字段可能属于词法外层类（成员/静态嵌套类引用外层常量），
                   resolve 阶段已把声明类记在 owner；实例字段属于当前类。 */
                const char *lookup_cls =
                    (e->u.name.is_field == 1 && e->u.name.owner)
                        ? e->u.name.owner
                        : S->cls->name;
                if (!field_lookup(S, lookup_cls, e->u.name.name, &fr)) {
                    if (e->u.name.is_field == 1 && lookup_cls &&
                        class_index(S, lookup_cls) < 0) {
                        ExternalFieldHit efh;
                        memset(&efh, 0, sizeof(efh));
                        if (resolve_external_field(S, lookup_cls,
                                                   e->u.name.name, &efh) == 0) {
                            if (!efh.is_static) {
                                external_field_hit_free(&efh);
                                fail_at(S, e->line, e->col, "undeclared variable");
                                return ast_ty_builtin(AST_TY_VOID);
                            }
                            e->ty = ext_generic_field_type(S, efh.decl_owner,
                                                           NULL, &efh);
                            external_field_hit_free(&efh);
                            return e->ty;
                        }
                    }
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
                const char *sup_args = NULL;
                if (S->cls && fr.owner && S->cls->super_name &&
                    fr.owner->name &&
                    strcmp(S->cls->super_name, fr.owner->name) == 0)
                    sup_args = S->cls->super_args;
                e->ty = local_subst_decl_type(S, &fr.field->type, fr.owner,
                                              S->cls, NULL, sup_args);
                return e->ty;
            }
            int idx = locals_find(&S->locals, e->u.name.name);
            if (idx < 0) {
                if (e->u.name.name &&
                    strcmp(e->u.name.name, "this") == 0 &&
                    S->in_instance_field_init && S->cls && S->cls->name) {
                    e->ty = ast_ty_object(S->cls->name);
                    char this_sig_buf[1024];
                    const char *this_sig = local_self_view_sig(
                        S, this_sig_buf, sizeof(this_sig_buf));
                    if (this_sig) e->ty.sig = sema_intern(S, this_sig);
                    return e->ty;
                }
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
            if (adapt_unbox_operand(S, &e->u.operand) != 0)
                return ast_ty_builtin(AST_TY_VOID);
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
            /* 浠讳竴渚ф槸 String 鏃讹紝+ 鏄嫾鎺ワ紙JLS 15.18.1锛夛紝缁撴灉浠嶆槸 String */
            if (l.kind == AST_TY_STRING || r.kind == AST_TY_STRING) {
                if (e->u.bin.op != AST_OP_ADD) {
                    fail_at(S, e->line, e->col,
                            "only + can concatenate strings");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                AstTypeRef other = (l.kind == AST_TY_STRING) ? r : l;
                if (other.kind != AST_TY_STRING &&
                    numeric_category(other) < 0 &&
                    other.kind != AST_TY_BOOL &&
                    !is_ref_type(other)) {
                    fail_at(S, e->line, e->col,
                            "string concatenation requires a numeric, boolean, or String operand");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                e->ty = ast_ty_builtin(AST_TY_STRING);
                return e->ty;
            }
            /* 绉讳綅锛氬乏鎿嶄綔鏁?int/long锛屽彸鎿嶄綔鏁板繀椤绘槸鏁存暟锛涚獎鏁存暟鎸?int 杩愮畻銆?*/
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

            /* 鍘熷绫诲瀷涓庡寘瑁呯被鍨嬫瘮杈冩椂鎸夊€兼瘮杈冿紝鍏堟媶鍖呰渚э紱涓や釜鍖呰寮曠敤浠嶄繚鐣欏紩鐢ㄦ瘮杈冦€?*/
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

            /* 关系运算两侧都是包装数值时先拆箱，例如 Long <= Long。
               == / != 仍按引用比较，不在这里拆箱。 */
            if (e->u.cmp.op != AST_CMP_EQ && e->u.cmp.op != AST_CMP_NE) {
                if (adapt_unbox_operand(S, &e->u.cmp.lhs) != 0 ||
                    adapt_unbox_operand(S, &e->u.cmp.rhs) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                l = e->u.cmp.lhs->ty;
                r = e->u.cmp.rhs->ty;
            }

            /* == / !=锛氫袱绔殕寮曠敤锛堝惈 null锛夆啋 寮曠敤姣旇緝锛涘惁鍒欓』鏁板€?*/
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
            AstTypeRef lt = type_of(S, e->u.logic.lhs);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (lt.kind != AST_TY_BOOL) {
                AstTypeRef lu = unboxed_type_ref(lt);
                if (lu.kind == AST_TY_BOOL &&
                    adapt_unbox_expr(S, &e->u.logic.lhs,
                                     ast_ty_builtin(AST_TY_BOOL)) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            }
            int logic_mark = S->locals.count;
            if (scope_push(S, logic_mark) != 0)
                return ast_ty_builtin(AST_TY_VOID);
            if (e->u.logic.op == AST_LOGI_AND)
                declare_true_patterns(S, e->u.logic.lhs);
            else
                declare_false_patterns(S, e->u.logic.lhs);
            AstTypeRef rt = type_of(S, e->u.logic.rhs);
            scope_pop(S);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (rt.kind != AST_TY_BOOL) {
                AstTypeRef ru = unboxed_type_ref(rt);
                if (ru.kind == AST_TY_BOOL &&
                    adapt_unbox_expr(S, &e->u.logic.rhs,
                                     ast_ty_builtin(AST_TY_BOOL)) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = ast_ty_builtin(AST_TY_BOOL);
            return e->ty;
        }
        case AST_EX_COND: {
            AstTypeRef ct = type_of(S, e->u.cond.cond);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            int cond_mark = S->locals.count;
            if (scope_push(S, cond_mark) != 0) return ast_ty_builtin(AST_TY_VOID);
            if (declare_true_patterns(S, e->u.cond.cond) != 0) {
                scope_pop(S);
                return ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef tt = type_of(S, e->u.cond.then_expr);
            scope_pop(S);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (scope_push(S, cond_mark) != 0) return ast_ty_builtin(AST_TY_VOID);
            if (declare_false_patterns(S, e->u.cond.cond) != 0) {
                scope_pop(S);
                return ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef et = type_of(S, e->u.cond.else_expr);
            scope_pop(S);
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

            /* 娣峰悎涓夊厓鍒嗘敮锛氫竴渚ф槸鍘熷鏁板€?boolean锛屽彟涓€渚ф槸绮剧‘鍖呰绫诲瀷鏃讹紝
               鍏堟媶鍖呰渚э紝闅忓悗澶嶇敤鏅€氭暟鍊兼彁鍗囨垨 boolean 鍒嗘敮妫€鏌ャ€?*/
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
                /* 涓嶅悓鏁板€煎寘瑁呯被鍨嬬浉閬囨椂鎸?JLS 鏁板€兼潯浠惰〃杈惧紡鍙屼晶鎷嗙骞舵彁鍗囷紱
                   鍚岀被鍨嬪寘瑁呭垎鏀繚鐣欏紩鐢ㄧ粨鏋滐紝閬垮厤鏀瑰彉 null/瀵硅薄鍚屼竴鎬ц涔夈€?*/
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

            /* 寮曠敤鏉′欢缁撴灉鍙兘鏄?Number/Object 绛夎秴绫诲瀷锛涜嫢鏌愪竴渚т粛鏄師濮嬪€硷紝
               闇€瑕佸厛瑁呯锛屼繚璇佷袱涓垎鏀湪瀛楄妭鐮佸眰閮芥槸寮曠敤鏍堢被鍨嬨€傜簿纭寘瑁呮贩鍚?               閫氬父宸插湪涓婇潰鎷嗙骞惰蛋鏁板€兼潯浠惰〃杈惧紡锛岃繖閲屽鐞嗚绠卞悗寮曠敤瀹藉寲銆?*/
            if (result.kind == AST_TY_OBJECT) {
                if (adapt_boxing_expr(S, &e->u.cond.then_expr, result) != 0 ||
                    adapt_boxing_expr(S, &e->u.cond.else_expr, result) != 0) {
                    return ast_ty_builtin(AST_TY_VOID);
                }

                /* StackMap 鐢熸垚鍣ㄤ笉鑷璁＄畻瀹屾暣 JLS lub锛屼笖灞€閮ㄦЫ浼氭寜瀹為檯瀛樺叆
                   绫诲瀷娴佹晱鎰熸敹绐勶細鍗充娇鍒嗘敮 AST 澹版槑绫诲瀷涓?result 鐩稿悓锛屽眬閮ㄦЫ甯?                   涔熷彲鑳芥槸鏇村叿浣撶殑 Integer锛岃€屾柟娉曡皟鐢ㄥ抚鏄?Number銆傝繖閲岀粺涓€鎶?                   闈?null 寮曠敤鍒嗘敮 checkcast 鍒?result锛屼繚璇佹眹鍚堝抚绫诲瀷涓€鑷淬€?*/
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
            AstTypeRef boxed_prim = unboxed_type_ref(vt);
            int boxed_numeric = numeric_category(vt) < 0 &&
                                boxed_prim.kind != AST_TY_VOID &&
                                boxed_prim.kind != AST_TY_BOOL &&
                                numeric_category(boxed_prim) >= 0;
            if (!boxed_numeric &&
                (numeric_category(vt) < 0 || vt.kind == AST_TY_BOOL)) {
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

            if (boxed_numeric) {
                /* 包装类型 ++/-- 在写回前拆箱再装箱，不能走原始类型 iinc。 */
                return rewrite_boxed_incdec(S, e, target, vt, boxed_prim);
            }
            e->ty = vt;
            return vt;
        }
        case AST_EX_CALL: {
            /* 已完成解析/合成的调用（如拆箱包装的 Integer.intValue()）再次
               经过 type_of 时保持原调用节点，不能按未解析的静态限定调用重查。 */
            if (e->u.call.desc && e->u.call.decl_owner &&
                (e->u.call.invoke_kind != 0 || e->u.call.synthetic))
                return e->ty;
            e->u.call.varargs_pack_from = -1; /* 榛樿涓嶆墦鍖咃紱鍛戒腑 varargs 鍚庡啀鏀?*/
            if (prepare_call_arg_types(S, e->u.call.args,
                                       e->u.call.arg_count) != 0)
                return ast_ty_builtin(AST_TY_VOID);
            free(e->u.call.desc);
            e->u.call.desc = NULL;

            /* 1) 闄愬畾绫诲悕璋冪敤 Foo.bar() */
            if (e->u.call.owner) {
                int oi = class_index(S, e->u.call.owner);
                if (oi >= 0) {
                    MethodRef mr;
                    if (!method_lookup(S, e->u.call.owner, e->u.call.name, e->u.call.args,
                                       e->u.call.arg_count, &mr)) {
                        /* 本地子类限定调用继承自外部父类的静态方法，例如
                           ClassUtils.getMostSpecificMethod（子类与 Spring 父类同名）。 */
                        int ext_rc = apply_external_inherited_lookup(
                            S, e, e->u.call.owner, e->u.call.owner, 0);
                        if (ext_rc > 0) return e->ty;
                        if (ext_rc < 0 || S->failed)
                            return ast_ty_builtin(AST_TY_VOID);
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
                    AstMethod gtmp;
                    const AstMethod *callee = mr.method;
                    int gtmp_used = 0;
                    if (mr.method->generic_sig) {
                        if (local_generic_apply_method(S, mr.owner, NULL,
                                e->u.call.args, e->u.call.arg_count,
                                mr.method, &gtmp, NULL) != 0) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        callee = &gtmp;
                        gtmp_used = 1;
                    }
                    if (check_call_args(S, e, callee) != 0) {
                        if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    if (gtmp_used)
                        local_generic_infer_poly_returns(S, mr.owner, NULL,
                                                         e->u.call.args,
                                                         e->u.call.arg_count,
                                                         mr.method, &gtmp);
                    if (check_ast_method_throws(S, callee, e->line, e->col) != 0) {
                        if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    call_set_varargs_pack(S, e, callee);
                    e->u.call.decl_owner = dup_text(mr.owner->name);
                    e->u.call.desc = build_ast_descriptor(S, mr.method);
                    if (!e->u.call.decl_owner || !e->u.call.desc) {
                        if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                        fail_at(S, e->line, e->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    e->u.call.invoke_kind = AST_CALL_STATIC;
                    e->u.call.owner_iface = S->classes[oi].decl->is_interface;
                    e->ty = callee->return_type;
                    if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                    return e->ty;
                }
                /* classpath 涓婄殑绫伙紙渚嬪 JDK 闈欐€佹柟娉曟垨棰勭紪璇戣緟鍔╃被锛?*/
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
                    if (getenv("CSGC_DEBUG_ARGS"))
                        fprintf(stderr, "EXTDESC FAIL owner=%s name=%s desc=%s\n",
                                e->u.call.owner, e->u.call.name,
                                hit.desc ? hit.desc : "(null)");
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
                ext_generic_infer_poly_returns(
                    S, &hit, e->u.call.owner, NULL,
                    e->u.call.args, e->u.call.arg_count, &tmp);
                if (check_checked_exception_names(S, hit.throws_names,
                                                  hit.throws_count,
                                                  e->line, e->col) != 0) {
                    free(tmp.params);
                    external_method_hit_free(&hit);
                    return ast_ty_builtin(AST_TY_VOID);
                }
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

            /* 2) 鏄惧紡鎺ユ敹鑰咃細obj.m(...) / super.m(...) / I.super.m(...) */
            if (e->u.call.receiver) {
                if (e->u.call.receiver->kind == AST_EX_IFACE_SUPER) {
                    return resolve_iface_super_call(S, e);
                }
                AstTypeRef rt = type_of(S, e->u.call.receiver);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                rt = type_var_bound_receiver(S, rt, e->u.call.name,
                                             e->u.call.arg_count);
                if (e->u.call.name &&
                    strcmp(e->u.call.name, "getClass") == 0 &&
                    e->u.call.arg_count == 0 && is_ref_type(rt)) {
                    char rtb[512];
                    const char *rd = ty_desc(rt, rtb, sizeof(rtb));
                    char gsig[600];
                    snprintf(gsig, sizeof(gsig),
                             "Ljava/lang/Class<+%s>;",
                             rd ? rd : "Ljava/lang/Object;");
                    free(e->u.call.desc);
                    e->u.call.desc = dup_text("()Ljava/lang/Class;");
                    free(e->u.call.decl_owner);
                    e->u.call.decl_owner = dup_text("java/lang/Object");
                    e->u.call.invoke_kind = AST_CALL_VIRTUAL;
                    e->ty = ast_ty_object("java/lang/Class");
                    e->ty.sig = sema_intern(S, gsig);
                    return e->ty;
                }
                if (e->u.call.name && strcmp(e->u.call.name, "clone") == 0 &&
                    e->u.call.arg_count == 0 && is_ref_type(rt) &&
                    (rt.kind == AST_TY_STRING_ARRAY || rt.kind == AST_TY_INT_ARRAY ||
                     rt.kind == AST_TY_LONG_ARRAY || rt.kind == AST_TY_BYTE_ARRAY ||
                     rt.kind == AST_TY_CHAR_ARRAY || rt.kind == AST_TY_SHORT_ARRAY ||
                     rt.kind == AST_TY_FLOAT_ARRAY || rt.kind == AST_TY_DOUBLE_ARRAY ||
                     rt.kind == AST_TY_BOOL_ARRAY || rt.kind == AST_TY_REF_ARRAY ||
                     rt.kind == AST_TY_STRING_ARRAY2 || rt.kind == AST_TY_REF_ARRAY2 ||
                     rt.kind == AST_TY_INT_ARRAY2 || rt.kind == AST_TY_LONG_ARRAY2 ||
                     rt.kind == AST_TY_BYTE_ARRAY2 || rt.kind == AST_TY_CHAR_ARRAY2 ||
                     rt.kind == AST_TY_SHORT_ARRAY2 || rt.kind == AST_TY_FLOAT_ARRAY2 ||
                     rt.kind == AST_TY_DOUBLE_ARRAY2 || rt.kind == AST_TY_BOOL_ARRAY2 ||
                     rt.kind == AST_TY_STRING_ARRAY3 || rt.kind == AST_TY_REF_ARRAY3 ||
                     rt.kind == AST_TY_INT_ARRAY3 || rt.kind == AST_TY_LONG_ARRAY3 ||
                     rt.kind == AST_TY_BYTE_ARRAY3 || rt.kind == AST_TY_CHAR_ARRAY3 ||
                     rt.kind == AST_TY_SHORT_ARRAY3 || rt.kind == AST_TY_FLOAT_ARRAY3 ||
                     rt.kind == AST_TY_DOUBLE_ARRAY3 || rt.kind == AST_TY_BOOL_ARRAY3)) {
                    char adesc[512];
                    const char *ad = ty_desc(rt, adesc, sizeof(adesc));
                    e->u.call.name = e->u.call.name;
                    free(e->u.call.desc);
                    e->u.call.desc = dup_text("()Ljava/lang/Object;");
                    free(e->u.call.decl_owner);
                    e->u.call.decl_owner = dup_text(ad ? ad : "java/lang/Object");
                    e->u.call.invoke_kind = AST_CALL_VIRTUAL;
                    e->ty = rt;
                    return e->ty;
                }
                MethodRef mr;
                int unit_recv = (rt.kind == AST_TY_OBJECT && rt.cls &&
                                 class_index(S, rt.cls) >= 0);
                if (!unit_recv) {
                    /* classpath / Bootstrap 涓婄殑澶栭儴绫伙細娌℃湁 AST锛屾寜 class 鏂囦欢鎻忚堪绗﹁В鏋愩€?                       String 涔熸槸杩欐潯璺緞锛坖ava/lang/String.class锛夌殑鐗逛緥銆?*/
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
                            if (getenv("CSGC_DEBUG_ARGS"))
                                fprintf(stderr, "[EXT-INST-STATIC] owner=%s name=%s\n",
                                        ext_owner, e->u.call.name ? e->u.call.name : "-");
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
                        if (getenv("CSGC_DEBUG_ARGS") && e->u.call.name &&
                            strcmp(e->u.call.name, "addRule") == 0)
                            fprintf(stderr, "ADDRULE hitdesc=%s pc=%d p1k=%d p1cls=%s\n",
                                    hit.desc ? hit.desc : "-", tmp.param_count,
                                    tmp.param_count > 1 ? (int)tmp.params[1].type.kind : -1,
                                    tmp.param_count > 1 && tmp.params[1].type.cls
                                        ? tmp.params[1].type.cls : "-");
                        if (check_call_args(S, e, &tmp) != 0) {
                            free(tmp.params);
                            free(hit.desc);
                            free(hit.decl_owner);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        ext_generic_infer_poly_returns(
                            S, &hit, ext_owner, rt.sig,
                            e->u.call.args, e->u.call.arg_count, &tmp);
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
                        call_set_varargs_pack(S, e, &tmp);
                        e->ty = tmp.return_type;
                        free(tmp.params);
                        int invoke_super_owner = e->u.call.receiver->kind == AST_EX_SUPER;
                        /* JVMS 4.4.2：invokevirtual/invokeinterface 的限定类型是
                           接收者静态类型，不能写成声明方法的包私有父类（如
                           StringBuilder.length 实际声明在 AbstractStringBuilder）。 */
                        e->u.call.decl_owner = dup_text(
                            invoke_super_owner && hit.decl_owner
                                ? hit.decl_owner
                                : ext_owner);
                        if (!e->u.call.decl_owner) {
                            free(hit.desc);
                            free(hit.decl_owner);
                            fail_at(S, e->line, e->col, "out of memory");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        e->u.call.desc = hit.desc;
                        /* 鎺ユ敹鑰呴潤鎬佺被鍨嬫槸鎺ュ彛鏃剁敤 invokeinterface锛涚被鎺ユ敹鑰呯户鎵垮埌鐨?                           鎺ュ彛榛樿鏂规硶浠嶈蛋 invokevirtual锛岀敱 VM 鐨勯粯璁ゆ柟娉曢€夋嫨鍏滃簳銆?                           super.m() 蹇呴』闈欐€佺粦瀹氬埌鐩存帴鐖剁被锛屽惁鍒欏瓙绫昏鍐欎細琚櫄鍒嗘淳閫掑綊鍛戒腑銆?*/
                        int invoke_iface = hit.receiver_is_interface;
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
                        const char *acc_host = protected_accessor_host(
                            S, hit.access, hit.decl_owner);
                        if (acc_host) {
                            char *acc_name = sema_request_accessor(
                                S, acc_host, e->u.call.name, e->u.call.desc,
                                hit.is_static, e->line, e->col);
                            if (acc_name) {
                                free(e->u.call.name);
                                e->u.call.name = dup_text(acc_name);
                                free(e->u.call.decl_owner);
                                e->u.call.decl_owner = dup_text(acc_host);
                                e->u.call.invoke_kind = hit.is_static
                                                            ? AST_CALL_STATIC
                                                            : AST_CALL_VIRTUAL;
                                e->u.call.owner_iface = 0;
                                e->u.call.synthetic = 1;
                            }
                        }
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
                /* 本类有同名重载但实参不匹配（如本地 registerMapping 4 参，
                   调用的是外部父类继承的 3 参 registerMapping）：先尝试外部继承方法。 */
                if (!params_applicable(S, mr.method, e->u.call.args,
                                       e->u.call.arg_count) &&
                    !params_applicable_varargs_pack(S, mr.method,
                                                    e->u.call.args,
                                                    e->u.call.arg_count)) {
                    int special = e->u.call.receiver->kind == AST_EX_SUPER;
                    int ext_rc = apply_external_inherited_lookup(
                        S, e, rt.cls, rt.cls, special);
                    if (ext_rc > 0) return e->ty;
                    if (ext_rc < 0 || S->failed)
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
                AstMethod gtmp;
                const AstMethod *callee = mr.method;
                int gtmp_used = 0;
                char view_buf[1024];
                const char *view_sig = local_receiver_view_sig(
                    S, rt.cls, rt.sig, mr.owner->name, view_buf,
                    sizeof(view_buf));
                if (mr.method->generic_sig) {
                    if (local_generic_apply_method(S, mr.owner, view_sig,
                            e->u.call.args, e->u.call.arg_count,
                            mr.method, &gtmp, NULL) != 0) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    callee = &gtmp;
                    gtmp_used = 1;
                }
                if (check_call_args(S, e, callee) != 0) {
                    if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (gtmp_used)
                    local_generic_infer_poly_returns(S, mr.owner, view_sig,
                                                     e->u.call.args,
                                                     e->u.call.arg_count,
                                                     mr.method, &gtmp);
                if (check_ast_method_throws(S, callee, e->line, e->col) != 0) {
                    if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                    return ast_ty_builtin(AST_TY_VOID);
                }
                call_set_varargs_pack(S, e, callee);
                /* super.m() 涓?private 鏂规硶閮芥槸銆岄潤鎬佺粦瀹氥€嶏紝
                   姝ｆ槸 JVM 鎶?invokespecial 鐣欑粰瀹冧滑鐨勫師鍥狅紙JVMS 6.5锛夈€?*/
                int is_special = e->u.call.receiver->kind == AST_EX_SUPER ||
                                 (mr.method->access == AST_ACCESS_PRIVATE &&
                                  S->cls && mr.owner && S->cls->name &&
                                  strcmp(mr.owner->name, S->cls->name) == 0);
                /* JVMS 4.4.2锛氬父閲忔睜閲岀殑 owner 鏄€岄檺瀹氱被鍨嬨€嶏紙qualifying type锛夛紝
                   涔熷氨鏄帴鏀惰€呯殑闈欐€佺被鍨嬶紱鎺ュ彛绫诲瀷蹇呴』閰?InterfaceMethodref锛?                   鎵€浠ヨ繖閲屽悓鏃跺喅瀹氫簡鍙?invokevirtual 杩樻槸 invokeinterface銆?*/
                e->u.call.decl_owner = dup_text(
                    is_special ? mr.owner->name
                               : (rt.cls ? rt.cls : mr.owner->name));
                e->u.call.desc = build_ast_descriptor(S, mr.method);
                if (!e->u.call.decl_owner || !e->u.call.desc) {
                    if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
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
                e->ty = callee->return_type;
                if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                return e->ty;
            }

            /* 3) 鏃犻檺瀹氬悕锛氭湰绫绘垨鐖剁被閲岀殑鏂规硶锛涚洿鎺ョ埗绫诲湪 classpath 鏃惰蛋澶栭儴瑙ｆ瀽 */
            {
                MethodRef probe_mr;
                if (method_lookup(S, S->cls->name, e->u.call.name,
                                  e->u.call.args, e->u.call.arg_count,
                                  &probe_mr) &&
                    !params_applicable(S, probe_mr.method, e->u.call.args,
                                       e->u.call.arg_count) &&
                    !params_applicable_varargs_pack(S, probe_mr.method,
                                                    e->u.call.args,
                                                    e->u.call.arg_count)) {
                    int ext_rc = apply_external_inherited_lookup(
                        S, e, S->cls->name, S->cls->name, 0);
                    if (ext_rc > 0) return e->ty;
                    if (ext_rc < 0 || S->failed)
                        return ast_ty_builtin(AST_TY_VOID);
                }
            }
            MethodRef mr;
            if (!method_lookup(S, S->cls->name, e->u.call.name, e->u.call.args,
                               e->u.call.arg_count, &mr)) {
                int ext_rc = apply_external_inherited_lookup(
                    S, e, S->cls->name, S->cls->name, 0);
                if (ext_rc > 0) return e->ty;
                if (ext_rc < 0 || S->failed) {
                    return ast_ty_builtin(AST_TY_VOID);
                }
                /* 3.1) 静态导入的静态方法：import static Type.m; / import static Type.*; */
                if (S->program && e->u.call.name) {
                    for (int imi = 0; imi < S->program->import_count; imi++) {
                        const AstImport *im = &S->program->imports[imi];
                        if (!im || !im->is_static || !im->name) continue;
                        char dotted[512];
                        if (!im->is_wildcard) {
                            const char *ld = strrchr(im->name, '.');
                            if (!ld || strcmp(ld + 1, e->u.call.name) != 0)
                                continue;
                            size_t n = (size_t)(ld - im->name);
                            if (n >= sizeof(dotted)) continue;
                            memcpy(dotted, im->name, n);
                            dotted[n] = 0;
                        } else {
                            snprintf(dotted, sizeof(dotted), "%s", im->name);
                        }
                        char ownerbuf[512];
                        if (!sema_dotted_binary_class(S, dotted, ownerbuf,
                                                      sizeof(ownerbuf)))
                            continue;
                        int oci = class_index(S, ownerbuf);
                        if (oci >= 0) {
                            MethodRef smr;
                            if (!method_lookup(S, ownerbuf, e->u.call.name,
                                               e->u.call.args,
                                               e->u.call.arg_count, &smr) ||
                                !smr.method->is_static)
                                continue;
                            if (method_access_check(S, e, smr.owner->name,
                                                    smr.method->access) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            if (check_call_args(S, e, smr.method) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            if (check_ast_method_throws(S, smr.method,
                                                        e->line, e->col) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            call_set_varargs_pack(S, e, smr.method);
                            e->u.call.decl_owner = dup_text(smr.owner->name);
                            e->u.call.desc = build_ast_descriptor(S, smr.method);
                            e->u.call.invoke_kind = AST_CALL_STATIC;
                            e->u.call.owner_iface = smr.owner->is_interface;
                            e->ty = smr.method->return_type;
                            if (!e->u.call.decl_owner || !e->u.call.desc) {
                                fail_at(S, e->line, e->col, "out of memory");
                                return ast_ty_builtin(AST_TY_VOID);
                            }
                            return e->ty;
                        }
                        ExternalMethodHit hit;
                        if (resolve_external_static_method(
                                S, ownerbuf, e->u.call.name, e->u.call.args,
                                e->u.call.arg_count, &hit) != 0)
                            continue;
                        char what[192];
                        snprintf(what, sizeof(what), "%s()", e->u.call.name);
                        if (access_check(S, hit.access, hit.decl_owner, what,
                                         e->line, e->col) != 0) {
                            external_method_hit_free(&hit);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        AstMethod tmp;
                        if (external_desc_to_ast_method(S, hit.desc, hit.flags,
                                                        &tmp) != 0) {
                            external_method_hit_free(&hit);
                            fail_at(S, e->line, e->col, "unknown method call");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        ext_generic_apply_method(S, &hit, ownerbuf, NULL,
                                                 e->u.call.args,
                                                 e->u.call.arg_count, &tmp);
                        if (check_call_args(S, e, &tmp) != 0) {
                            free(tmp.params);
                            external_method_hit_free(&hit);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        ext_generic_infer_poly_returns(
                            S, &hit, ownerbuf, NULL, e->u.call.args,
                            e->u.call.arg_count, &tmp);
                        if (check_checked_exception_names(
                                S, hit.throws_names, hit.throws_count,
                                e->line, e->col) != 0) {
                            free(tmp.params);
                            external_method_hit_free(&hit);
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        call_set_varargs_pack(S, e, &tmp);
                        e->ty = tmp.return_type;
                        free(tmp.params);
                        e->u.call.decl_owner = dup_text(hit.decl_owner);
                        e->u.call.desc = hit.desc;
                        hit.desc = NULL;
                        hit.decl_owner = NULL;
                        e->u.call.invoke_kind = AST_CALL_STATIC;
                        e->u.call.owner_iface = hit.is_interface_owner;
                        for (int ti = 0; ti < hit.throws_count; ti++)
                            free(hit.throws_names[ti]);
                        free(hit.throws_names);
                        if (!e->u.call.decl_owner || !e->u.call.desc) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        return e->ty;
                    }
                }
                /* 词法外层：内部类/匿名类可无限定调用外层实例方法，
                   改写成接收者为 this.this$0（可多级链）。 */
                {
                    const AstClass *ac = S->cls;
                    AstExpr *recv = NULL;
                    const char *cur_ty = S->cls->name;
                    while (ac && ac->outer_name && !ac->is_local &&
                           !ac->is_static_nested &&
                           (!ac->is_anonymous || ac->has_outer_this)) {
                        AstExpr *th = ast_alloc_expr();
                        AstExpr *fo = ast_alloc_expr();
                        if (!th || !fo) {
                            fail_at(S, e->line, e->col, "out of memory");
                            return ast_ty_builtin(AST_TY_VOID);
                        }
                        th->kind = AST_EX_NAME;
                        th->line = e->line;
                        th->col = e->col;
                        th->u.name.name = dup_text("this");
                        th->ty = ast_ty_object(cur_ty);
                        fo->kind = AST_EX_FIELD;
                        fo->line = e->line;
                        fo->col = e->col;
                        fo->u.field.object = recv ? recv : th;
                        fo->u.field.name = dup_text("this$0");
                        fo->u.field.decl_owner = dup_text(cur_ty);
                        fo->ty = ast_ty_object(ac->outer_name);
                        recv = fo;
                        cur_ty = ac->outer_name;
                        MethodRef omr;
                        if (method_lookup(S, ac->outer_name, e->u.call.name,
                                          e->u.call.args, e->u.call.arg_count, &omr) &&
                            !omr.method->is_static) {
                            if (method_access_check(S, e, omr.owner->name,
                                                    omr.method->access) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            if (check_call_args(S, e, omr.method) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            if (check_ast_method_throws(S, omr.method,
                                                        e->line, e->col) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            call_set_varargs_pack(S, e, omr.method);
                            e->u.call.receiver = recv;
                            e->u.call.decl_owner = dup_text(omr.owner->name);
                            e->u.call.desc = build_ast_descriptor(S, omr.method);
                            e->u.call.invoke_kind =
                                AST_CALL_VIRTUAL; /* 外部类私有方法：同 nest，非当前类，用 invokevirtual */
                            e->ty = omr.method->return_type;
                            if (!e->u.call.decl_owner || !e->u.call.desc) {
                                fail_at(S, e->line, e->col, "out of memory");
                                return ast_ty_builtin(AST_TY_VOID);
                            }
                            const char *acc_host = protected_accessor_host(
                                S, omr.method->access, omr.owner->name);
                            if (acc_host && recv && recv->ty.cls &&
                                strcmp(recv->ty.cls, acc_host) == 0) {
                                char *acc_name = sema_request_accessor(
                                    S, acc_host, e->u.call.name, e->u.call.desc,
                                    0, e->line, e->col);
                                if (acc_name) {
                                    free(e->u.call.name);
                                    e->u.call.name = dup_text(acc_name);
                                    free(e->u.call.decl_owner);
                                    e->u.call.decl_owner = dup_text(acc_host);
                                    e->u.call.invoke_kind = AST_CALL_VIRTUAL;
                                    e->u.call.synthetic = 1;
                                }
                            }
                            return e->ty;
                        }
                        int oi2 = class_index(S, cur_ty);
                        ac = oi2 >= 0 ? S->classes[oi2].decl : NULL;
                    }
                }
                {
                    int ei = class_index(S, S->cls->name);
                    const AstClass *ec = ei >= 0 ? S->classes[ei].decl : NULL;
                    for (int guard = 0; ec && ec->outer_name && guard < 32; guard++) {
                        MethodRef smr;
                        if (method_lookup(S, ec->outer_name, e->u.call.name,
                                          e->u.call.args, e->u.call.arg_count, &smr) &&
                            smr.method->is_static) {
                            if (method_access_check(S, e, smr.owner->name,
                                                    smr.method->access) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            if (check_call_args(S, e, smr.method) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            if (check_ast_method_throws(S, smr.method,
                                                        e->line, e->col) != 0)
                                return ast_ty_builtin(AST_TY_VOID);
                            call_set_varargs_pack(S, e, smr.method);
                            e->u.call.decl_owner = dup_text(smr.owner->name);
                            e->u.call.desc = build_ast_descriptor(S, smr.method);
                            e->u.call.invoke_kind = AST_CALL_STATIC;
                            e->ty = smr.method->return_type;
                            if (!e->u.call.decl_owner || !e->u.call.desc) {
                                fail_at(S, e->line, e->col, "out of memory");
                                return ast_ty_builtin(AST_TY_VOID);
                            }
                            return e->ty;
                        }
                        int oi2 = class_index(S, ec->outer_name);
                        ec = oi2 >= 0 ? S->classes[oi2].decl : NULL;
                    }
                }
                fail_at(S, e->line, e->col, "unknown method call");
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (method_access_check(S, e, mr.owner->name, mr.method->access) != 0) {
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (!mr.method->is_static) {
                if ((!S->method || S->method->is_static) && !S->in_instance_field_init) {
                    fail_at(S, e->line, e->col, "instance method call from static context");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr, "SYNTH_THIS2 cls=%s method=%s call=%s line=%d\n",
                            S->cls && S->cls->name ? S->cls->name : "?",
                            S->method && S->method->name ? S->method->name : "?",
                            e->u.call.name ? e->u.call.name : "?", e->line);
                e->u.call.receiver = synthetic_this_expr(S, e->line, e->col);
                if (!e->u.call.receiver) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
            }
            AstMethod gtmp;
            const AstMethod *callee = mr.method;
            int gtmp_used = 0;
            char view_buf[1024];
            char self_sig_buf[1024];
            const char *self_sig = local_self_view_sig(S, self_sig_buf,
                                                       sizeof(self_sig_buf));
            const char *view_sig = local_receiver_view_sig(
                S, S->cls ? S->cls->name : NULL, self_sig, mr.owner->name,
                view_buf, sizeof(view_buf));
            if (getenv("CSGC_DEBUG_INFER"))
                fprintf(stderr, "[UNQUAL-CALL] name=%s mname=%s gs=%s pc=%d tp=%s\n",
                        e->u.call.name ? e->u.call.name : "-",
                        mr.method->name ? mr.method->name : "-",
                        mr.method->generic_sig ? mr.method->generic_sig : "-",
                        mr.method->param_count,
                        mr.method->type_params ? mr.method->type_params : "-");
            if (mr.method->generic_sig) {
                if (local_generic_apply_method(S, mr.owner, view_sig,
                        e->u.call.args, e->u.call.arg_count,
                        mr.method, &gtmp, NULL) != 0) {
                    fail_at(S, e->line, e->col, "out of memory");
                    return ast_ty_builtin(AST_TY_VOID);
                }
                callee = &gtmp;
                gtmp_used = 1;
            }
            if (check_call_args(S, e, callee) != 0) {
                if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                return ast_ty_builtin(AST_TY_VOID);
            }
            if (gtmp_used)
                local_generic_infer_poly_returns(S, mr.owner, view_sig,
                                                 e->u.call.args,
                                                 e->u.call.arg_count,
                                                 mr.method, &gtmp);
            if (check_ast_method_throws(S, callee, e->line, e->col) != 0) {
                if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                return ast_ty_builtin(AST_TY_VOID);
            }
            call_set_varargs_pack(S, e, callee);
            /* 鏃犻檺瀹氬悕璋冪敤鐨勬帴鏀惰€呮槸闅愬紡 this锛岄檺瀹氱被鍨嬪氨鏄綋鍓嶇被鍨?*/
            if (mr.method->is_static) {
                e->u.call.decl_owner = dup_text(mr.owner->name);
                e->u.call.invoke_kind = AST_CALL_STATIC;
                e->u.call.owner_iface = mr.owner->is_interface;
            } else if (mr.method->access == AST_ACCESS_PRIVATE) {
                e->u.call.decl_owner = dup_text(mr.owner->name);
                /* 鎺ュ彛閲岀殑绉佹湁瀹炰緥鏂规硶锛歫avac 鍙?invokeinterface锛堜笉鐢?                   invokespecial锛夛紝鍥犱负瀹冧笉鏄€岀户鎵挎潵鐨勭埗瀹炵幇銆嶏紝鑰屾槸鍚屼竴涓?                   鎺ュ彛鍐呴儴鐨勬垚鍛橈紱绫荤殑绉佹湁鏂规硶浠嶇劧鏄?invokespecial銆?*/
                if (mr.owner->is_interface) {
                    e->u.call.invoke_kind = AST_CALL_INTERFACE;
                    e->u.call.owner_iface = 1;
                } else if (S->cls && S->cls->name && mr.owner &&
                           strcmp(mr.owner->name, S->cls->name) == 0) {
                    e->u.call.invoke_kind = AST_CALL_SPECIAL;
                } else {
                    /* 外部类/嵌套类的私有方法：同 nest 但非当前类，用 invokevirtual。 */
                    e->u.call.invoke_kind = AST_CALL_VIRTUAL;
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
                if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
                fail_at(S, e->line, e->col, "out of memory");
                return ast_ty_builtin(AST_TY_VOID);
            }
            e->ty = callee->return_type;
            if (gtmp_used) { free(gtmp.params); free(gtmp.throws_names); }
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
                case AST_TY_BOOL:
                    e->ty = ast_ty_builtin(d >= 3 ? AST_TY_BOOL_ARRAY3
                                                  : (d >= 2 ? AST_TY_BOOL_ARRAY2
                                                            : AST_TY_BOOL_ARRAY));
                    break;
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
                AstTypeRef got = type_of_target_call(S, rhs, lt);
                if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                if (!ty_assignable(S, lt, got)) {
                    if (getenv("CSGC_DEBUG_NAME"))
                        fprintf(stderr,
                                "ASSIGN_MISMATCH line=%d lt(k=%d cls=%s sig=%s) got(k=%d cls=%s sig=%s)\n",
                                e->line, (int)lt.kind, lt.cls ? lt.cls : "-",
                                lt.sig ? lt.sig : "-", (int)got.kind,
                                got.cls ? got.cls : "-", got.sig ? got.sig : "-");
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
                int rw = rewrite_enum_switch(S, sw, st, 1);
                if (rw < 0) return ast_ty_builtin(AST_TY_VOID);
                if (rw > 0) {
                    st = ast_ty_builtin(AST_TY_INT);
                } else {
                    fail_at(S, sw->line, sw->col, "switch selector must be int");
                    return ast_ty_builtin(AST_TY_VOID);
                }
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
                if (scan_switch_yields_block(S, &sw->cases[i].body,
                                             &res, &has_yield) != 0)
                    return ast_ty_builtin(AST_TY_VOID);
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
            e->ty = class_literal_type(S, e->u.class_lit.binary_name);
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
                /* Object 作为最宽泛引用类型，允许强转原始类型时先 checkcast 包装类再拆箱；
                   其他具体超类型（如 Number->int）仍按测试约束视为 inconvertible。 */
                if (src_unboxed.kind == AST_TY_VOID && ot.kind == AST_TY_OBJECT &&
                    ot.cls && strcmp(ot.cls, "java/lang/Object") == 0 &&
                    boxed_internal_name(dst_prim)) {
                    const char *wrapper = boxed_internal_name(dst_prim);
                    AstExpr *wc = ast_alloc_expr();
                    if (!wc) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    wc->kind = AST_EX_CAST;
                    wc->line = e->line;
                    wc->col = e->col;
                    wc->u.typeop.type_name = dup_text(wrapper);
                    wc->u.typeop.operand = operand;
                    if (!wc->u.typeop.type_name) {
                        fail_at(S, e->line, e->col, "out of memory");
                        return ast_ty_builtin(AST_TY_VOID);
                    }
                    AstTypeRef wt = type_of(S, wc);
                    if (S->failed) return ast_ty_builtin(AST_TY_VOID);
                    e->u.typeop.operand = wc;
                    operand = wc;
                    ot = wt;
                    src_unboxed = unboxed_type_ref(ot);
                }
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
                    /* 鎷嗙杞崲鍙兘鎼厤瀹藉寲锛涚獎鍖栧繀椤诲啀鍐欎竴灞傚師濮嬬被鍨?cast锛?                       渚嬪 (byte)(int) integer銆?*/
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
            if (e->u.typeop.type_args && e->u.typeop.type_args[0]) {
                target.type_args = e->u.typeop.type_args;
                SemTypeVar tvars[128];
                int tvn = 0;
                if (S->method && S->method->type_params)
                    tvn = sema_parse_type_vars(S, S->method->type_params, tvars, 128);
                if (S->cls && tvn < 128)
                    tvn += sema_collect_class_vars(S, S->cls, tvars + tvn, 128 - tvn);
                char csig[1024];
                if (build_type_sig(S, &target, tvars, tvn, csig, sizeof(csig)) && csig[0])
                    target.sig = sema_intern(S, csig);
            }
            AstExpr *operand = e->u.typeop.operand;
            AstTypeRef ot2 = type_of_expected(S, operand, target);
            if (S->failed) return ast_ty_builtin(AST_TY_VOID);
            if (getenv("CSGC_DEBUG_CAST"))
                fprintf(stderr, "DEBUG_CAST line=%d target=%s/%s ot2 kind=%d cls=%s sig=%s\n",
                        e->line, target.cls ? target.cls : "(null)",
                        target.sig ? target.sig : "(null)", ot2.kind,
                        ot2.cls ? ot2.cls : "(null)", ot2.sig ? ot2.sig : "(null)");

            if (!is_ref_type(ot2) &&
                !(ot2.kind == AST_TY_OBJECT && !ot2.cls)) {
                /* 瑁呯 cast 鍙仛绮剧‘瑁呯锛屾垨瑁呯鍚庡悜 Number/Serializable/Object
                   寮曠敤瀹藉寲锛涗笉鑳芥妸 int 鍏堝鍖?绐勫寲鍐嶇洿鎺ヨ绠辨垚 Long/Byte銆?                   闇€瑕佹暟鍊艰浆鎹㈡椂鐢卞祵濂楀師濮?cast 鏄惧紡琛ㄨ揪銆?*/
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
            if (!s->expr) return 0; /* print()/println() 鏃犲弬褰㈠紡 */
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
            AstTypeRef got = type_of_target_call(S, &s->expr, want);
            if (S->failed) return -1;
            if (want.kind == AST_TY_VOID) {
                fail_at(S, s->line, s->col, "void method cannot return a value");
                return -1;
            }
            if (!ty_assignable(S, want, got)) {
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr,
                            "RET_MISMATCH cls=%s method=%s want=%s(k%d cls=%s sig=%s) got=%s(k%d cls=%s sig=%s)\n",
                            S->cls && S->cls->name ? S->cls->name : "?",
                            S->method && S->method->name ? S->method->name : "?",
                            ty_display(want), want.kind,
                            want.cls ? want.cls : "(null)",
                            want.sig ? want.sig : "(null)", ty_display(got),
                            got.kind, got.cls ? got.cls : "(null)",
                            got.sig ? got.sig : "(null)");
                fail_at(S, s->line, s->col, "return type mismatch");
                return -1;
            }
            if (getenv("CSGC_DEBUG_INFER") && S->lambda_return_collect)
                fprintf(stderr, "LAMBDA-RET before got=%s kind=%d cls=%s sig=%s want=%s\n",
                        ty_display(got), (int)got.kind,
                        got.cls ? got.cls : "-", got.sig ? got.sig : "-",
                        ty_display(want));
            if (adapt_assignment_expr(S, &s->expr, want, 0) != 0)
                return -1;
            got = s->expr->ty;
            if (getenv("CSGC_DEBUG_INFER") && S->lambda_return_collect)
                fprintf(stderr, "LAMBDA-RET after got=%s kind=%d cls=%s sig=%s\n",
                        ty_display(got), (int)got.kind,
                        got.cls ? got.cls : "-", got.sig ? got.sig : "-");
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
            if (s->type.kind == AST_TY_VOID) {
                fail_at(S, s->line, s->col, "variable type cannot be void");
                return -1;
            }
            /* 只声明未初始化（后续再赋值）：没有待检查的初始化表达式。 */
            if (s->expr) {
                AstTypeRef got = type_of_target_call(S, &s->expr, s->type);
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
            if (s->is_compound && s->compound_op == AST_OP_ADD &&
                (s->type.kind == AST_TY_STRING ||
                 (s->type.kind == AST_TY_OBJECT && s->type.cls &&
                  (strcmp(s->type.cls, "java/lang/String") == 0 ||
                   strcmp(s->type.cls, "String") == 0)))) {
                /* String += x 按字符串拼接 s = s + x 脱糖 */
                AstExpr *lhs = calloc(1, sizeof(*lhs));
                AstExpr *bin = calloc(1, sizeof(*bin));
                if (!lhs || !bin) {
                    free(lhs);
                    free(bin);
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                lhs->kind = AST_EX_NAME;
                lhs->line = s->line;
                lhs->col = s->col;
                lhs->ty = s->type;
                lhs->u.name.name = s->name;
                lhs->u.name.is_field = s->name_is_field;
                lhs->u.name.owner =
                    (s->name_is_field == 1 && S->cls) ? S->cls->name : NULL;
                bin->kind = AST_EX_BIN;
                bin->line = s->line;
                bin->col = s->col;
                bin->u.bin.op = AST_OP_ADD;
                bin->u.bin.lhs = lhs;
                bin->u.bin.rhs = s->expr;
                s->expr = bin;
                s->is_compound = 0;
                s->compound_type = ast_ty_builtin(AST_TY_VOID);
            }
            AstTypeRef got = type_of_target_call(S, &s->expr, s->type);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, got)) {
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr,
                            "ST_ASSIGN_MISMATCH line=%d want(k=%d cls=%s sig=%s) got(k=%d cls=%s sig=%s)\n",
                            s->line, (int)s->type.kind,
                            s->type.cls ? s->type.cls : "-",
                            s->type.sig ? s->type.sig : "-", (int)got.kind,
                            got.cls ? got.cls : "-", got.sig ? got.sig : "-");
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
                /* 闈欐€佸瓧娈靛啓鍏ワ細resolve 鏈熷凡瑙ｆ瀽鍑哄０鏄庣被 */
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
                                         : type_of_target_call(S, &s->expr, s->type);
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
                                     : type_of_target_call(S, &s->expr, s->type);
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
                                     : type_of_target_call(S, &s->expr, s->type);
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
                ExternalFieldHit efh;
                memset(&efh, 0, sizeof(efh));
                if (ot.kind == AST_TY_OBJECT && ot.cls &&
                    resolve_local_external_field(S, ot.cls, s->name, &efh) == 0) {
                    if (efh.is_static) {
                        external_field_hit_free(&efh);
                        fail_at(S, s->line, s->col,
                                "static field accessed through instance");
                        return -1;
                    }
                    if (efh.is_final) {
                        external_field_hit_free(&efh);
                        fail_at(S, s->line, s->col,
                                "cannot assign a value to final variable");
                        return -1;
                    }
                    int wildcard_write_denied = 0;
                    s->type = ext_generic_field_type_ex(
                        S, efh.decl_owner, ot.sig, &efh, 1,
                        &wildcard_write_denied);
                    free(s->field_owner);
                    free(s->field_desc);
                    s->field_owner = dup_text(efh.decl_owner);
                    s->field_desc = dup_text(efh.desc);
                    external_field_hit_free(&efh);
                    AstTypeRef got = s->is_compound
                                         ? type_of(S, s->expr)
                                         : type_of_target_call(S, &s->expr, s->type);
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
                                 : type_of_target_call(S, &s->expr, s->type);
            if (S->failed) return -1;
            if (!ty_assignable(S, s->type, got)) {
                if (getenv("CSGC_DEBUG_NAME"))
                    fprintf(stderr,
                            "FSTORE_MISMATCH line=%d want(k=%d cls=%s sig=%s) got(k=%d cls=%s sig=%s)\n",
                            s->line, (int)s->type.kind,
                            s->type.cls ? s->type.cls : "-",
                            s->type.sig ? s->type.sig : "-", (int)got.kind,
                            got.cls ? got.cls : "-", got.sig ? got.sig : "-");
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
                                 : type_of_target_call(S, &s->expr, s->type);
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

            /* this(...) 杞彂鍒版湰绫伙紝super(...) 杞彂鍒扮洿鎺ョ埗绫伙紙JVMS 4.10.1.9锛?*/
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
                /* classpath 涓婄殑鐖剁被锛氭瀯閫犲櫒鎻忚堪绗︽潵鑷湡瀹炵被鏂囦欢 */
                char *desc = NULL;
                int pack_from = -1;
                AstTypeRef pack_elem;
                if (check_external_ctor_call(S, target, s->args, s->arg_count,
                                             s->line, s->col, 0, &desc,
                                             &pack_from, &pack_elem, NULL) != 0) {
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
            if (getenv("CSGC_DEBUG_ARGS")) {
                fprintf(stderr, "[CTOR-LOOKUP] target=%s argc=%d cls=%s\n", target, s->arg_count,
                        S->cls && S->cls->name ? S->cls->name : "-");
                for (int ai = 0; ai < s->arg_count; ai++) {
                    AstTypeRef at = s->args[ai] ? s->args[ai]->ty : ast_ty_builtin(AST_TY_VOID);
                    fprintf(stderr, "  ARG[%d] k=%d cls=%s sig=%s\n", ai, (int)at.kind,
                            at.cls ? at.cls : "-", at.sig ? at.sig : "-");
                }
                int ci2 = class_index(S, target);
                if (ci2 >= 0) {
                    const AstClass *cl2 = S->classes[ci2].decl;
                    for (int mi2 = 0; mi2 < cl2->method_count; mi2++) {
                        const AstMethod *m2 = &cl2->methods[mi2];
                        if (!m2->is_ctor) continue;
                        fprintf(stderr, "  CTOR pc=%d varargs=%d", m2->param_count, m2->is_varargs);
                        for (int pk = 0; pk < m2->param_count; pk++) {
                            AstTypeRef pt = m2->params[pk].type;
                            fprintf(stderr, " p%d(k=%d cls=%s sig=%s)", pk, (int)pt.kind,
                                    pt.cls ? pt.cls : "-", pt.sig ? pt.sig : "-");
                        }
                        fprintf(stderr, "\n");
                    }
                }
            }
            if (!ctor_lookup(S, target, s->args, s->arg_count, &mr)) {
                char msg[192];
                snprintf(msg, sizeof(msg), "no suitable constructor in '%s'", target);
                fail_at(S, s->line, s->col, msg);
                return -1;
            }
            if (getenv("CSGC_DEBUG_ARGS") && mr.method && mr.method->param_count > 0)
                fprintf(stderr, "[CTOR-SELECT] p0sig=%s p0cls=%s\n",
                        mr.method->params[0].type.sig ? mr.method->params[0].type.sig : "-",
                        mr.method->params[0].type.cls ? mr.method->params[0].type.cls : "-");
            if (mr.method == S->method) {
                fail_at(S, s->line, s->col, "recursive constructor invocation");
                return -1;
            }
            if (access_check(S, mr.method->access, mr.owner->name, target,
                             s->line, s->col) != 0) {
                return -1;
            }
            /* 构造器所属父类是带泛型实参的本地类型时，按 super_args 替换
               形参中的父类类型变量（如 AggregateSupplier<Collection<Object>>）。 */
            AstMethod inst_ctor = *mr.method;
            AstParam *inst_params = NULL;
            if (s->is_super && S->cls && S->cls->super_args &&
                S->cls->super_args[0] && mr.owner &&
                mr.method->param_count > 0) {
                inst_params = malloc((size_t)mr.method->param_count *
                                     sizeof(*inst_params));
                if (!inst_params) {
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                for (int pi = 0; pi < mr.method->param_count; pi++) {
                    inst_params[pi] = mr.method->params[pi];
                    inst_params[pi].type = local_subst_decl_type(
                        S, &mr.method->params[pi].type, mr.owner, S->cls,
                        NULL, S->cls->super_args);
                }
                inst_ctor.params = inst_params;
            }
            const AstMethod *call_m = inst_params ? &inst_ctor : mr.method;
            if (check_args_against(S, s->args, s->arg_count, call_m,
                                   s->line, s->col) != 0) {
                free(inst_params);
                return -1;
            }
            if (check_ast_method_throws(S, call_m, s->line, s->col) != 0) {
                free(inst_params);
                return -1;
            }
            s->ctor_varargs_pack_from = varargs_pack_start(
                S, call_m, s->args, s->arg_count, &s->ctor_varargs_elem);
            s->ctor_owner = dup_text(mr.owner->name);
            /* 描述符必须按父类声明的擦除形参生成，不能用按 super_args
               替换后的实例化形参（如 Base<T> 的 ctor 仍是 (Object)V）。 */
            s->ctor_desc = build_ast_descriptor(S, mr.method);
            free(inst_params);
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
            if (ast_ty_is_array(arr)) {
                AstTypeRef elem = ast_ty_element(arr);
                if (!ty_same(s->type, elem)) {
                    fail_at(S, s->line, s->col,
                            "for-each variable type must match array element type");
                    return -1;
                }
            } else if (arr.kind == AST_TY_OBJECT) {
                /* Iterable 源：从类型签名（如 Ljava/util/List<+Ljava/lang/Number;>;）
                   提取元素类型；原始类型或通配符按 Object 处理。 */
                AstTypeRef elem = ast_ty_object(sema_intern(S, "java/lang/Object"));
                const char *sig = arr.sig;
                const char *lt = sig ? strchr(sig, '<') : NULL;
                if (lt) {
                    /* 沿继承图把接收者视图映射到 java.lang.Iterable，取 T 实参：
                       覆盖 NamedContributors<T> extends Iterable<NamedContributor<T>>
                       这类本地接口经多层继承得到的元素类型。 */
                    int iter_done = 0;
                    if (arr.cls) {
                        ExtTypeMap imap, iformals;
                        memset(&imap, 0, sizeof(imap));
                        memset(&iformals, 0, sizeof(iformals));
                        if (ext_generic_formal_names(S, "java/lang/Iterable",
                                                     &iformals) &&
                            iformals.count > 0 &&
                            ext_generic_decl_map_with_sig(S, arr.cls, sig,
                                                          "java/lang/Iterable",
                                                          &imap)) {
                            for (int fi = 0; fi < imap.count; fi++) {
                                if (imap.items[fi].resolved != 1) continue;
                                if (strcmp(imap.items[fi].name,
                                           iformals.items[0].name) != 0)
                                    continue;
                                elem = imap.items[fi].type;
                                iter_done = 1;
                                break;
                            }
                        }
                    }
                    if (iter_done) {
                        /* already resolved via Iterable inheritance */
                    } else {
                    /* 本单元泛型类/方法签名里的类型变量按擦除上界解析，
                       避免把自身 T 当成未知通配符而回落 Object。 */
                    ExtTypeMap vmap;
                    memset(&vmap, 0, sizeof(vmap));
                    SemTypeVar vars[64];
                    int vn = 0;
                    if (S->cls)
                        vn = sema_collect_class_vars(S, S->cls, vars, 64);
                    for (int vi = 0; vi < vn; vi++) {
                        ext_map_put(S, &vmap, vars[vi].name,
                                    infer_var_ref(S, vars[vi].name,
                                                  vars[vi].erasure), 1);
                    }
                    if (S->method && S->method->type_params) {
                        SemTypeVar mvars[64];
                        int mn = sema_parse_type_vars(S, S->method->type_params, mvars, 64);
                        for (int vi = 0; vi < mn; vi++) {
                            if (!ext_map_find(&vmap, mvars[vi].name))
                                ext_map_put(S, &vmap, mvars[vi].name,
                                            infer_var_ref(S, mvars[vi].name,
                                                          mvars[vi].erasure), 1);
                        }
                    }
                    const char *p = lt + 1;
                    if (*p == '+' || *p == '-') p++;
                    if (*p == '*') {
                        elem = ast_ty_object(sema_intern(S, "java/lang/Object"));
                    } else {
                        AstTypeRef parsed;
                        const char *nxt = NULL;
                        if (generic_sig_parse_type(S, p, &vmap, NULL, &parsed,
                                                   &nxt)) {
                            elem = parsed;
                        }
                    }
                    }
                } else if (arr.cls) {
                    /* 本单元非参数化视图：查看本地类直接实现的 Iterable<T> 实参。 */
                    const AstClass *lc = ast_find_class(S->program, arr.cls);
                    if (lc) {
                        for (int ii = 0; ii < lc->iface_count; ii++) {
                            const char *iname = lc->ifaces ? lc->ifaces[ii] : NULL;
                            if (!iname ||
                                !(strcmp(iname, "java/lang/Iterable") == 0 ||
                                  (strlen(iname) > 9 &&
                                   strcmp(iname + strlen(iname) - 9, "/Iterable") == 0)))
                                continue;
                            if (lc->iface_args && lc->iface_args[ii]) {
                                AstTypeRef parsed;
                                if (sema_parse_src_arg_types(S, lc->iface_args[ii],
                                                             NULL, 0, &parsed, 1) > 0)
                                    elem = parsed;
                            }
                            break;
                        }
                    }
                    else if (arr.cls && class_index(S, arr.cls) < 0) {
                        /* 外部非泛型类（如 MutablePropertySources implements
                           Iterable<PropertySource<?>>）：沿外部继承图求出 Iterable 的元素实参。 */
                        ExtTypeMap imap;
                        memset(&imap, 0, sizeof(imap));
                        if (ext_generic_decl_map_with_sig(S, arr.cls, arr.sig,
                                                          "java/lang/Iterable",
                                                          &imap)) {
                            ExtTypeMap formals;
                            memset(&formals, 0, sizeof(formals));
                            ext_generic_formal_names(S, "java/lang/Iterable",
                                                     &formals);
                            for (int fi = 0; fi < imap.count; fi++) {
                                if (imap.items[fi].resolved != 1) continue;
                                if (formals.count > 0 &&
                                    strcmp(formals.items[0].name,
                                           imap.items[fi].name) != 0)
                                    continue;
                                elem = imap.items[fi].type;
                                break;
                            }
                        }
                    }
                }
                if (!ty_assignable(S, s->type, elem)) {
                    if (getenv("CSGC_DEBUG_NAME"))
                        fprintf(stderr,
                                "FE_MISMATCH arr=%s sig=%s var=%s vsig=%s elem=%s esig=%s tp=%s line=%d\n",
                                arr.cls ? arr.cls : "-",
                                arr.sig ? arr.sig : "-",
                                s->type.cls ? s->type.cls : "-",
                                s->type.sig ? s->type.sig : "-",
                                elem.cls ? elem.cls : "-",
                                elem.sig ? elem.sig : "-",
                                (S->cls && S->cls->type_params)
                                    ? S->cls->type_params : "-",
                                s->line);
                    fail_at(S, s->line, s->col,
                            "for-each variable type is not assignable from iterable element type");
                    return -1;
                }
            } else {
                fail_at(S, s->line, s->col,
                        "for-each requires an array or Iterable expression");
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
            /* 绫讳綋宸茬敱 parser 鎻愬崌涓虹嫭绔?AstClass 骞惰繘鍏ョ紪璇戝崟鍏冪被琛紝
               杩欓噷鍙槸澹版槑浣嶇疆鐨勫崰浣嶈鍙ワ紝杩愯鏈熸棤鍔ㄤ綔銆?*/
            return 0;
        case AST_ST_SWITCH: {
            AstTypeRef st = type_of(S, s->expr);
            if (S->failed) return -1;
            if (!is_int_type(st)) {
                if (st.kind == AST_TY_STRING) {
                    int srw = rewrite_string_switch_arrow(S, s, st);
                    if (srw < 0) return -1;
                    if (srw > 0) return typecheck_stmt(S, s);
                    fail_at(S, s->line, s->col,
                            "switch selector must be int or boolean");
                    return -1;
                }
                int rw = rewrite_enum_switch(S, s, st, 0);
                if (rw < 0) return -1;
                if (rw > 0) {
                    st = ast_ty_builtin(AST_TY_INT);
                } else {
                    fail_at(S, s->line, s->col, "switch selector must be int or boolean");
                    return -1;
                }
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
            if (getenv("CSGC_DEBUG_THROW"))
                fprintf(stderr, "DEBUG_THROW kind=%d cls=%s sig=%s\n", t.kind,
                        t.cls ? t.cls : "(null)", t.sig ? t.sig : "(null)");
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
            if (trc != 0) {
                S->try_depth--;
                if (has_res) scope_pop(S);
                return trc;
            }
            if (has_res) scope_pop(S);
            /* catch 块内的异常由同一 try 语句的 catch 子句处理（JLS 11.2.2），
               try_ctx 需在检查 catch 块期间保持压栈；finally 块不享受该捕获。 */
            int crc = 0;
            for (int i = 0; i < s->catch_count && crc == 0; i++) {
                AstCatch *c = &s->catches[i];
                if (validate_catch_types(S, c) != 0) {
                    crc = -1;
                    break;
                }
                AstTypeRef ety = catch_common_type(S, c);
                if (scope_push(S, S->locals.count) != 0) {
                    fail_at(S, c->line, c->col, "out of memory");
                    crc = -1;
                    break;
                }
                if (locals_add(S, c->var_name, ety, c->line, c->col) < 0) {
                    scope_pop(S);
                    crc = -1;
                    break;
                }
                if (typecheck_block(S, &c->body, 0) != 0) {
                    scope_pop(S);
                    crc = -1;
                    break;
                }
                scope_pop(S);
            }
            S->try_depth--;
            if (crc != 0) return crc;
            if (s->has_finally && typecheck_block(S, &s->finally_block, 1) != 0) return -1;
            return 0;
        }
        case AST_ST_IF: {
            type_of(S, s->expr);
            if (S->failed) return -1;
            if (s->expr && s->expr->ty.kind == AST_TY_OBJECT &&
                unboxed_type_ref(s->expr->ty).kind == AST_TY_BOOL &&
                adapt_unbox_expr(S, &s->expr, ast_ty_builtin(AST_TY_BOOL)) != 0)
                return -1;
            int tc_mark = S->locals.count;
            int fw_base = S->final_written_count;
            const AstField **fw_then = NULL;
            int fw_then_n = 0;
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
                fw_then_n = S->final_written_count - fw_base;
                if (fw_then_n > 0) {
                    fw_then = malloc((size_t)fw_then_n * sizeof(*fw_then));
                    if (!fw_then) {
                        fail_at(S, s->line, s->col, "out of memory");
                        return -1;
                    }
                    memcpy(fw_then, S->final_written + fw_base,
                           (size_t)fw_then_n * sizeof(*fw_then));
                }
                S->final_written_count = fw_base;
                if (scope_push(S, tc_mark) != 0) {
                    free(fw_then);
                    fail_at(S, s->line, s->col, "out of memory");
                    return -1;
                }
                if (declare_false_patterns(S, s->expr) != 0 ||
                    typecheck_block(S, &s->else_block, 1) != 0) {
                    scope_pop(S);
                    free(fw_then);
                    return -1;
                }
                scope_pop(S);
                for (int fi = 0; fi < fw_then_n; fi++) {
                    int seen = 0;
                    for (int fj = fw_base; fj < S->final_written_count; fj++)
                        if (S->final_written[fj] == fw_then[fi]) { seen = 1; break; }
                    if (seen) continue;
                    if (S->final_written_count >= S->final_written_cap) {
                        int cap = S->final_written_cap ? S->final_written_cap * 2 : 8;
                        const AstField **tmp = realloc(S->final_written,
                                                       (size_t)cap * sizeof(*tmp));
                        if (!tmp) {
                            free(fw_then);
                            fail_at(S, s->line, s->col, "out of memory");
                            return -1;
                        }
                        S->final_written = tmp;
                        S->final_written_cap = cap;
                    }
                    S->final_written[S->final_written_count++] = fw_then[fi];
                }
                free(fw_then);
                if (block_always_abrupt(&s->else_block) &&
                    declare_true_patterns(S, s->expr) != 0)
                    return -1;
                if (block_always_abrupt(&s->then_block) &&
                    declare_false_patterns(S, s->expr) != 0)
                    return -1;
            } else if (block_always_abrupt(&s->then_block)) {
                if (declare_false_patterns(S, s->expr) != 0) return -1;
            }
            return 0;
        }
        case AST_ST_WHILE: {
            type_of(S, s->expr);
            if (S->failed) return -1;
            if (s->expr && s->expr->ty.kind == AST_TY_OBJECT &&
                unboxed_type_ref(s->expr->ty).kind == AST_TY_BOOL &&
                adapt_unbox_expr(S, &s->expr, ast_ty_builtin(AST_TY_BOOL)) != 0)
                return -1;
            int tcm = S->locals.count;
            if (scope_push(S, tcm) != 0) {
                fail_at(S, s->line, s->col, "out of memory");
                return -1;
            }
            if (declare_true_patterns(S, s->expr) != 0) {
                scope_pop(S);
                return -1;
            }
            S->loop_depth++;
            int rc = typecheck_block(S, &s->then_block, 1);
            S->loop_depth--;
            scope_pop(S);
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
            if (!S->failed && s->expr && s->expr->ty.kind == AST_TY_OBJECT &&
                unboxed_type_ref(s->expr->ty).kind == AST_TY_BOOL &&
                adapt_unbox_expr(S, &s->expr, ast_ty_builtin(AST_TY_BOOL)) != 0)
                return -1;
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
                if (s->for_cond->ty.kind == AST_TY_OBJECT &&
                    unboxed_type_ref(s->for_cond->ty).kind == AST_TY_BOOL &&
                    adapt_unbox_expr(S, &s->for_cond,
                                     ast_ty_builtin(AST_TY_BOOL)) != 0) {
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

/* throws 子句可写方法/类的类型变量（如 <X extends Throwable> ... throws X）：
   按类型变量擦除上界判断是否 Throwable 子类型。 */
static int throws_type_is_throwable(Sema *S, const AstMethod *m,
                                   const char *tn) {
    if (type_is_throwable(S, ast_ty_object(tn))) return 1;
    SemTypeVar vars[128];
    int vn = 0;
    if (m && m->type_params)
        vn = sema_parse_type_vars(S, m->type_params, vars, 128);
    if (S->cls && vn < 128)
        vn += sema_collect_class_vars(S, S->cls, vars + vn, 128 - vn);
    for (int i = 0; i < vn; i++) {
        if (strcmp(vars[i].name, tn) == 0 &&
            vars[i].erasure &&
            type_is_throwable(S, ast_ty_object(vars[i].erasure)))
            return 1;
    }
    return 0;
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
        if (!throws_type_is_throwable(S, m, tn)) {
            fail_at(S, m->line, m->col, "throws type must be a Throwable subtype");
            return -1;
        }
    }
    if (init_method_params(S, m) != 0) return -1;
    return typecheck_block(S, &m->body, 1);
}

static int pass_typecheck(Sema *S, AstClass *cl) {
    S->cls = cl;
    /* JLS 12.1.4 只是把 public static void main(String[]) 定义为入口点，
       并不禁止同名的实例方法或不同参数的重载（如
       SpringApplicationBuilder.main(Class<?>)）。运行时找不到合格入口
       由启动器报错，编译期不能对所有 main 同名方法一律要求 static。 */
    locals_reset(S);
    S->method = NULL;
    for (int i = 0; i < cl->field_count; i++) {
        AstField *f = &cl->fields[i];
        if (!f->init) continue;
        S->in_instance_field_init = !f->is_static;
        AstTypeRef got = type_of_target_call(S, &f->init, f->type);
        S->in_instance_field_init = 0;
        if (S->failed) return -1;
        if (!ty_assignable(S, f->type, got)) {
            if (getenv("CSGC_DEBUG_NAME"))
                fprintf(stderr,
                        "DEBUG_FIELD cls=%s field=%s want=%s got=%s kind=%d/%d cls=%s/%s\n",
                        cl->name ? cl->name : "?", f->name ? f->name : "?",
                        ty_display(f->type), ty_display(got), f->type.kind,
                        got.kind, f->type.cls ? f->type.cls : "(null)",
                        got.cls ? got.cls : "(null)");
            fail_at(S, f->line, f->col, "field initializer type mismatch");
            return -1;
        }
        if (adapt_assignment_expr(S, &f->init, f->type, 0) != 0) return -1;
    }
    for (int i = 0; i < cl->static_block_count; i++) {
        locals_reset(S);
        AstMethod tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.name = "<clinit>";
        tmp.return_type = ast_ty_builtin(AST_TY_VOID);
        tmp.is_static = 1;
        S->method = &tmp;
        S->in_instance_field_init = 0;
        S->loop_depth = 0;
        S->switch_depth = 0;
        S->final_written_count = 0;
        if (typecheck_block(S, &cl->static_blocks[i].block, 1) != 0)
            return -1;
    }
    for (int i = 0; i < cl->instance_block_count; i++) {
        locals_reset(S);
        AstMethod tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.name = "<init>";
        tmp.return_type = ast_ty_builtin(AST_TY_VOID);
        tmp.is_ctor = 1;
        S->method = &tmp;
        S->in_instance_field_init = 1;
        S->loop_depth = 0;
        S->switch_depth = 0;
        S->final_written_count = 0;
        int r = typecheck_block(S, &cl->instance_blocks[i].block, 1);
        S->in_instance_field_init = 0;
        if (r != 0) return -1;
    }
    for (int i = 0; i < cl->method_count; i++) {
        if (typecheck_method(S, &cl->methods[i]) != 0) return -1;
    }
    return 0;
}

/* ---------- finally 鍖哄煙绂佹 return/break锛堣寖鍥?A锛?---------- */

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
            return 0;  /* 鍚庣画璇彞涓嶅彲杈撅紝涓旇鍧椾笉浠?return 缁撴潫 */
        }
    }
    return 0;
}

/* 块是否必定以 abrupt completion 结束（含 break/continue），用于判断
   if 之后的 instanceof 模式变量是否在流作用域内仍然确定匹配。 */
static int stmt_always_abrupt(const AstStmt *s) {
    if (!s) return 0;
    if (stmt_always_returns(s)) return 1;
    switch (s->kind) {
        case AST_ST_RETURN:
        case AST_ST_BREAK:
        case AST_ST_CONTINUE:
            return 1;
        case AST_ST_IF:
            if (s->then_block.count == 0 || s->else_block.count == 0) return 0;
            return block_always_abrupt(&s->then_block) &&
                   block_always_abrupt(&s->else_block);
        case AST_ST_BLOCK:
        case AST_ST_SYNC:
            return block_always_abrupt(&s->then_block);
        case AST_ST_LABEL:
            return s->labeled_stmt && stmt_always_abrupt(s->labeled_stmt);
        default:
            return 0;
    }
}

static int block_always_abrupt(const AstBlock *b) {
    if (!b) return 0;
    for (int i = 0; i < b->count; i++) {
        if (stmt_always_abrupt(&b->items[i])) return 1;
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
        case AST_ST_SYNC:
            return block_always_returns(&s->then_block);
        case AST_ST_WHILE:
            /* 瀛楅潰 true 涓斿惊鐜綋鍐呮病鏈夊彲閫€鍑鸿寰幆鐨?break 鏃朵笉浼氳蛋鍒板潡鏈熬銆?*/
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
            /* for 闄嶇硸鍚庤嫢 cond 鎭掔湡鍒欑瓑鍚?while(true)锛涚己鐪?cond 瑙嗕负鎭掔湡 */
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
        if (m->is_abstract || m->is_native) continue;   /* 鎶借薄/native 鏂规硶娌℃湁鏂规硶浣?*/
        if (m->return_type.kind == AST_TY_VOID) continue;
        if (!block_always_returns(&m->body)) {
            fail_at(S, m->line, m->col, "missing return statement");
            return -1;
        }
    }
    return 0;
}

static int sema_is_ident_char(unsigned char c, int first) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           c == '_' || c == '$' || (!first && c >= '0' && c <= '9');
}

/* 浠?P1 淇濈暀鐨勭被鍨嬪弬鏁版簮鐮佹憳瑕侊紙濡?"< K , V extends Number >"锛変腑鎻愬彇
   绫诲瀷鍙橀噺鍚嶅強鎿﹂櫎涓婄晫锛岀敤浜庡０鏄庝晶娉涘瀷鐨勬摝闄よ涔夈€?*/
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

/* 收集类自身及其外层类的类型变量：匿名/局部/成员嵌套类可使用外层类型变量
   （JLS 6.5.5），与 javac 的擦除和泛型签名保持一致。 */
static int sema_collect_class_vars(Sema *S, const AstClass *cl,
                                   SemTypeVar *out, int max) {
    if (!S || !cl || !out || max <= 0) return 0;
    int n = sema_parse_type_vars(S, cl->type_params, out, max);
    const AstClass *enc = cl;
    for (int depth = 0; depth < 16 && n < max; depth++) {
        const char *on = enc ? enc->outer_name : NULL;
        if (!on || !on[0]) break;
        const AstClass *outer = NULL;
        if (S->program) {
            for (int j = 0; j < S->program->class_count; j++) {
                const AstClass *cand = &S->program->classes[j];
                if (cand != enc && cand->name &&
                    strcmp(cand->name, on) == 0) {
                    outer = cand;
                    break;
                }
            }
        }
        if (!outer) break;
        if (outer->type_params && outer->type_params[0])
            n += sema_parse_type_vars(S, outer->type_params, out + n, max - n);
        enc = outer;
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

static int sig_is_var(const SemTypeVar *vars, int n, const char *name) {
    const char *er = NULL;
    return sema_type_var_erasure(vars, n, name, &er);
}

static void sig_append(char *out, size_t cap, size_t *used, const char *s) {
    if (!out || !s) return;
    size_t n = strlen(s);
    if (*used + n + 1 > cap) {
        size_t room = (*used + 1 < cap) ? cap - *used - 1 : 0;
        if (room) memcpy(out + *used, s, room);
        *used = cap ? cap - 1 : 0;
        if (cap) out[*used] = 0;
        return;
    }
    memcpy(out + *used, s, n);
    *used += n;
    out[*used] = 0;
}

/* 把源码风格类型串（已由 names 解析类名，可能带空白）转为 JVM Signature。 */
static int sig_from_source(Sema *S, const char **pp, const SemTypeVar *vars,
                           int n, char *out, size_t cap, size_t *used) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '?') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "extends", 7) == 0 && !isalnum((unsigned char)p[7])) {
            p += 7;
            sig_append(out, cap, used, "+");
            if (!sig_from_source(S, &p, vars, n, out, cap, used)) return 0;
            *pp = p;
            return 1;
        }
        if (strncmp(p, "super", 5) == 0 && !isalnum((unsigned char)p[5])) {
            p += 5;
            sig_append(out, cap, used, "-");
            if (!sig_from_source(S, &p, vars, n, out, cap, used)) return 0;
            *pp = p;
            return 1;
        }
        sig_append(out, cap, used, "*");
        *pp = p;
        return 1;
    }
    char base[512];
    size_t blen = 0;
    base[0] = 0;
    if (isalpha((unsigned char)*p) || *p == '_' || *p == '$') {
        char name[256];
        int nl = 0;
        while (*p && (isalnum((unsigned char)*p) || *p == '_' || *p == '$' ||
                      *p == '/' || *p == '.')) {
            if (nl < (int)sizeof(name) - 1) name[nl++] = *p;
            p++;
        }
        name[nl] = 0;
        /* 基本类型 */
        const char *prim = NULL;
        if (!strcmp(name, "boolean")) prim = "Z";
        else if (!strcmp(name, "byte")) prim = "B";
        else if (!strcmp(name, "short")) prim = "S";
        else if (!strcmp(name, "char")) prim = "C";
        else if (!strcmp(name, "int")) prim = "I";
        else if (!strcmp(name, "long")) prim = "J";
        else if (!strcmp(name, "float")) prim = "F";
        else if (!strcmp(name, "double")) prim = "D";
        if (prim) {
            strcpy(base, prim);
            blen = strlen(base);
        } else if (sig_is_var(vars, n, name)) {
            snprintf(base, sizeof(base), "T%s;", name);
            blen = strlen(base);
        } else {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '<') {
                p++;
                base[blen++] = 'L';
                for (const char *q = name; *q && blen + 2 < sizeof(base); q++)
                    base[blen++] = (*q == '.') ? '/' : *q;
                base[blen++] = '<';
                base[blen] = 0;
                while (*p) {
                    while (*p == ' ' || *p == '\t') p++;
                    if (*p == '>') { p++; break; }
                    if (!sig_from_source(S, &p, vars, n, base, sizeof(base), &blen))
                        return 0;
                    while (*p == ' ' || *p == '\t') p++;
                    if (*p == ',') { p++; continue; }
                    if (*p == '>') { p++; break; }
                    return 0;
                }
                if (blen + 2 < sizeof(base)) {
                    base[blen++] = '>';
                    base[blen++] = ';';
                    base[blen] = 0;
                }
            } else {
                base[blen++] = 'L';
                for (const char *q = name; *q && blen + 2 < sizeof(base); q++)
                    base[blen++] = (*q == '.') ? '/' : *q;
                base[blen++] = ';';
                base[blen] = 0;
            }
        }
    } else {
        return 0;
    }
    int dims = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (p[0] == '[' && p[1] == ']') { p += 2; dims++; continue; }
        break;
    }
    for (int i = 0; i < dims; i++) sig_append(out, cap, used, "[");
    sig_append(out, cap, used, base);
    *pp = p;
    return 1;
}

static int build_type_sig(Sema *S, const AstTypeRef *t,
                          const SemTypeVar *vars, int n,
                          char *out, size_t cap) {
    if (!t || !out || cap == 0) return 0;
    out[0] = 0;
    size_t used = 0;
    if (t->sig && t->sig[0]) {
        sig_append(out, cap, &used, t->sig);
        return 1;
    }
    int adims = 0;
    if (t->kind == AST_TY_REF_ARRAY || t->kind == AST_TY_STRING_ARRAY ||
        t->kind == AST_TY_INT_ARRAY || t->kind == AST_TY_LONG_ARRAY ||
        t->kind == AST_TY_BYTE_ARRAY || t->kind == AST_TY_CHAR_ARRAY ||
        t->kind == AST_TY_SHORT_ARRAY || t->kind == AST_TY_FLOAT_ARRAY ||
        t->kind == AST_TY_DOUBLE_ARRAY || t->kind == AST_TY_BOOL_ARRAY)
        adims = 1;
    else if (t->kind == AST_TY_REF_ARRAY2 || t->kind == AST_TY_STRING_ARRAY2 ||
             t->kind == AST_TY_INT_ARRAY2 || t->kind == AST_TY_LONG_ARRAY2 ||
             t->kind == AST_TY_BYTE_ARRAY2 || t->kind == AST_TY_CHAR_ARRAY2 ||
             t->kind == AST_TY_SHORT_ARRAY2 || t->kind == AST_TY_FLOAT_ARRAY2 ||
             t->kind == AST_TY_DOUBLE_ARRAY2 || t->kind == AST_TY_BOOL_ARRAY2)
        adims = 2;
    else if (t->kind == AST_TY_REF_ARRAY3 || t->kind == AST_TY_STRING_ARRAY3 ||
             t->kind == AST_TY_INT_ARRAY3 || t->kind == AST_TY_LONG_ARRAY3 ||
             t->kind == AST_TY_BYTE_ARRAY3 || t->kind == AST_TY_CHAR_ARRAY3 ||
             t->kind == AST_TY_SHORT_ARRAY3 || t->kind == AST_TY_FLOAT_ARRAY3 ||
             t->kind == AST_TY_DOUBLE_ARRAY3 || t->kind == AST_TY_BOOL_ARRAY3)
        adims = 3;
    if (t->cls && sig_is_var(vars, n, t->cls)) {
        char tmp[192];
        size_t pos = 0;
        for (int ai = 0; ai < adims; ai++) tmp[pos++] = '[';
        snprintf(tmp + pos, sizeof(tmp) - pos, "T%s;", t->cls);
        sig_append(out, cap, &used, tmp);
        return 1;
    }
    if (t->type_args && t->type_args[0] &&
        (t->kind == AST_TY_OBJECT || t->kind == AST_TY_REF_ARRAY ||
         t->kind == AST_TY_REF_ARRAY2 || t->kind == AST_TY_REF_ARRAY3)) {
        const char *cls = t->cls ? t->cls : "java/lang/Object";
        for (int ai = 0; ai < adims; ai++) sig_append(out, cap, &used, "[");
        sig_append(out, cap, &used, "L");
        for (const char *q = cls; *q; q++) {
            char c[2] = { (*q == '.') ? '/' : *q, 0 };
            sig_append(out, cap, &used, c);
        }
        sig_append(out, cap, &used, "<");
        const char *p = t->type_args;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') { p++; continue; }
            if (!sig_from_source(S, &p, vars, n, out, cap, &used)) return 0;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
        }
        sig_append(out, cap, &used, ">;");
        return 1;
    }
    char dbuf[2048];
    const char *d = ty_desc(*t, dbuf, sizeof(dbuf));
    if (!d) return 0;
    sig_append(out, cap, &used, d);
    return 1;
}

static void append_class_sig_args(Sema *S, char *out, size_t cap, size_t *used,
                                  const char *name, const char *args,
                                  const SemTypeVar *vars, int n) {
    if (!name) name = "java/lang/Object";
    sig_append(out, cap, used, "L");
    for (const char *q = name; *q; q++) {
        char c[2] = { (*q == '.') ? '/' : *q, 0 };
        sig_append(out, cap, used, c);
    }
    if (args && args[0]) {
        sig_append(out, cap, used, "<");
        const char *p = args;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') { p++; continue; }
            if (!sig_from_source(S, &p, vars, n, out, cap, used)) break;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
        }
        sig_append(out, cap, used, ">");
    }
    sig_append(out, cap, used, ";");
}

/* 把 "<T extends A & B, U>" 转成 JVM 形参签名 "<T:LA;:LB;U:Ljava/lang/Object;>"。 */
static int build_formals_sig(Sema *S, const char *text,
                             const SemTypeVar *vars, int n,
                             char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (!text) return 0;
    const char *p = strchr(text, '<');
    if (!p) return 0;
    p++;
    size_t used = 0;
    sig_append(out, cap, &used, "<");
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (*p == '>' || !*p) break;
        if (!(isalpha((unsigned char)*p) || *p == '_' || *p == '$')) break;
        char pname[128];
        int pl = 0;
        while (*p && (isalnum((unsigned char)*p) || *p == '_' || *p == '$')) {
            if (pl < (int)sizeof(pname) - 1) pname[pl++] = *p;
            p++;
        }
        pname[pl] = 0;
        sig_append(out, cap, &used, pname);
        while (*p == ' ' || *p == '\t') p++;
        int bounds = 0;
        if (strncmp(p, "extends", 7) == 0 && !isalnum((unsigned char)p[7])) {
            p += 7;
            for (;;) {
                while (*p == ' ' || *p == '\t') p++;
                sig_append(out, cap, &used, ":");
                if (!sig_from_source(S, &p, vars, n, out, cap, &used)) break;
                bounds++;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '&') { p++; continue; }
                break;
            }
        }
        if (!bounds) sig_append(out, cap, &used, ":Ljava/lang/Object;");
        while (*p && *p != ',' && *p != '>') p++;
        if (*p == ',') p++;
    }
    sig_append(out, cap, &used, ">");
    return 1;
}

static void norm_ast_type(Sema *S, AstTypeRef *t, const SemTypeVar *vars,
                          int n) {
    if (!t) return;
    const char *orig_cls = t->cls;
    int had_var = orig_cls && sig_is_var(vars, n, orig_cls);
    int had_args = t->type_args && t->type_args[0];
    if (!t->sig && orig_cls && (had_var || had_args)) {
        char sbuf[1024];
        if (build_type_sig(S, t, vars, n, sbuf, sizeof(sbuf)) && sbuf[0])
            t->sig = sema_intern(S, sbuf);
    }
    if (!t->cls) return;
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

/* 澹版槑渚ф硾鍨嬬涓€姝ワ細鎶婄被/鏂规硶绫诲瀷鍙橀噺鎿﹂櫎鎴愪笂鐣岋紙榛樿 Object锛夛紝
   淇濊瘉绛惧悕/鎻忚堪绗?灞€閮ㄥ彉閲忎笌璋冪敤鍏煎鎬ф鏌ュ彲鐢ㄣ€?*/
/* ---------- P2.2 注解语义：类型名归一后的元素值求值与保留策略 ---------- */

static const char *sema_anno_last_seg(const char *s) {
    if (!s) return "";
    const char *p = s;
    for (const char *q = s; *q; q++) {
        if (*q == '/' || *q == '.') p = q + 1;
    }
    return p;
}

static int sema_anno_expr_enum_name(const AstExpr *e, char **out_name) {
    if (!e) return 0;
    if (e->kind == AST_EX_FIELD && e->u.field.name) {
        *out_name = e->u.field.name;
        return 1;
    }
    if (e->kind == AST_EX_NAME && e->u.name.name) {
        *out_name = e->u.name.name;
        return 1;
    }
    return 0;
}

static int sema_anno_meta_external(Sema *S, const char *type_name,
                                   int *retention, char *rep, size_t repcap) {
    if (!S || !type_name || !type_name[0]) return 0;
    for (int i = 0; i < S->anno_meta_count; i++) {
        if (strcmp(S->anno_meta_cache[i].name, type_name) == 0) {
            if (!S->anno_meta_cache[i].found) return 0;
            if (retention) *retention = S->anno_meta_cache[i].retention;
            if (rep && repcap) {
                strncpy(rep, S->anno_meta_cache[i].repeatable, repcap - 1);
                rep[repcap - 1] = 0;
            }
            return 1;
        }
    }
    char bin[256];
    size_t n = strlen(type_name);
    if (n >= sizeof(bin)) return 0;
    for (size_t i = 0; i <= n; i++)
        bin[i] = type_name[i] == '.' ? '/' : type_name[i];
    size_t len = 0;
    uint8_t *bytes = NULL;
    if (cp_read_class(S->classpath, bin, &bytes, &len) != 0 || !bytes) return 0;
    CfAnnoMeta meta;
    int ok = (cf_read_annotation_meta(bytes, len, &meta) == 0);
    free(bytes);
    int slot = -1;
    if (S->anno_meta_count < (int)(sizeof(S->anno_meta_cache) /
                                   sizeof(S->anno_meta_cache[0])))
        slot = S->anno_meta_count++;
    if (slot >= 0) {
        strncpy(S->anno_meta_cache[slot].name, type_name,
                sizeof(S->anno_meta_cache[slot].name) - 1);
        S->anno_meta_cache[slot].name[sizeof(S->anno_meta_cache[slot].name) - 1] = 0;
        S->anno_meta_cache[slot].found = ok ? 1 : 0;
        S->anno_meta_cache[slot].retention = ok ? meta.retention : -2;
        snprintf(S->anno_meta_cache[slot].repeatable,
                 sizeof(S->anno_meta_cache[slot].repeatable), "%.*s",
                 (int)sizeof(S->anno_meta_cache[slot].repeatable) - 1,
                 ok ? meta.repeatable : "");
    }
    if (!ok) return 0;
    if (retention) *retention = meta.retention;
    if (rep && repcap) {
        strncpy(rep, meta.repeatable, repcap - 1);
        rep[repcap - 1] = 0;
    }
    return 1;
}

static int sema_anno_visibility(Sema *S, AstAnno *a) {
    const char *last = sema_anno_last_seg(a->type_name);
    AstClass *tc = (AstClass *)ast_find_class(S->program, a->type_name);
    if (tc) {
        for (int i = 0; i < tc->anno_count; i++) {
            AstAnno *meta = tc->anno_list[i];
            if (!meta || strcmp(sema_anno_last_seg(meta->type_name), "Retention"))
                continue;
            for (int k = 0; k < meta->elem_count; k++) {
                if (strcmp(meta->elems[k].name, "value") != 0) continue;
                AstAnnoValue *v = meta->elems[k].value;
                if (!v) continue;
                char *nm = NULL;
                if (v->kind == 11 && v->name) {
                    nm = v->name;
                } else if (v->kind == 0) {
                    if (!sema_anno_expr_enum_name(v->expr, &nm)) continue;
                } else {
                    continue;
                }
                if (!strcmp(nm, "SOURCE")) return -1;
                if (!strcmp(nm, "CLASS")) return 0;
                if (!strcmp(nm, "RUNTIME")) return 1;
            }
        }
        return 0; /* 本地 @interface 默认 CLASS 保留 */
    }
    int retention = -2;
    if (sema_anno_meta_external(S, a->type_name, &retention, NULL, 0) &&
        retention != -2) {
        return retention;
    }
    if (!strcmp(last, "Override") || !strcmp(last, "SuppressWarnings"))
        return -1;
    if (!strcmp(last, "Deprecated") || !strcmp(last, "FunctionalInterface") ||
        !strcmp(last, "SafeVarargs"))
        return 1;
    return 1; /* 外部注解未知保留策略，按运行时可见输出 */
}

static int sema_eval_anno_value_ex(Sema *S, AstAnnoValue *v, int expected);

static int sema_anno_array_elem_kind(int k) {
    switch (k) {
        case AST_TY_BYTE_ARRAY: return AST_TY_BYTE;
        case AST_TY_CHAR_ARRAY: return AST_TY_CHAR;
        case AST_TY_SHORT_ARRAY: return AST_TY_SHORT;
        case AST_TY_BOOL_ARRAY: return AST_TY_BOOL;
        case AST_TY_INT_ARRAY: return AST_TY_INT;
        case AST_TY_LONG_ARRAY: return AST_TY_LONG;
        case AST_TY_FLOAT_ARRAY: return AST_TY_FLOAT;
        case AST_TY_DOUBLE_ARRAY: return AST_TY_DOUBLE;
        default: return -1;
    }
}

static void sema_anno_apply_expected(AstAnnoValue *v, int expected) {
    if (!v || expected < 0) return;
    switch (expected) {
        case AST_TY_BYTE:
            if (v->kind >= 1 && v->kind <= 6) {
                v->kind = 5;
                v->i = (int8_t)v->i;
            }
            break;
        case AST_TY_SHORT:
            if (v->kind >= 1 && v->kind <= 6) {
                v->kind = 6;
                v->i = (int16_t)v->i;
            }
            break;
        case AST_TY_CHAR:
            if (v->kind >= 1 && v->kind <= 6) {
                v->kind = 4;
                v->i = (uint16_t)v->i;
            }
            break;
        case AST_TY_INT:
            if (v->kind >= 1 && v->kind <= 6) v->kind = 1;
            break;
        case AST_TY_LONG:
            if (v->kind >= 1 && v->kind <= 6) v->kind = 2;
            break;
        case AST_TY_FLOAT:
            if (v->kind >= 1 && v->kind <= 6) {
                v->d = (double)(float)v->i;
                v->kind = 7;
            }
            break;
        case AST_TY_DOUBLE:
            if (v->kind >= 1 && v->kind <= 6) {
                v->d = (double)v->i;
                v->kind = 8;
            } else if (v->kind == 7) {
                v->kind = 8;
            }
            break;
        default:
            break;
    }
}

static int sema_anno_is_array_kind(int k) {
    switch (k) {
        case AST_TY_BYTE_ARRAY: case AST_TY_BYTE_ARRAY2: case AST_TY_BYTE_ARRAY3:
        case AST_TY_CHAR_ARRAY: case AST_TY_CHAR_ARRAY2: case AST_TY_CHAR_ARRAY3:
        case AST_TY_SHORT_ARRAY: case AST_TY_SHORT_ARRAY2: case AST_TY_SHORT_ARRAY3:
        case AST_TY_BOOL_ARRAY: case AST_TY_BOOL_ARRAY2: case AST_TY_BOOL_ARRAY3:
        case AST_TY_INT_ARRAY: case AST_TY_INT_ARRAY2: case AST_TY_INT_ARRAY3:
        case AST_TY_LONG_ARRAY: case AST_TY_LONG_ARRAY2: case AST_TY_LONG_ARRAY3:
        case AST_TY_FLOAT_ARRAY: case AST_TY_FLOAT_ARRAY2: case AST_TY_FLOAT_ARRAY3:
        case AST_TY_DOUBLE_ARRAY: case AST_TY_DOUBLE_ARRAY2: case AST_TY_DOUBLE_ARRAY3:
        case AST_TY_STRING_ARRAY: case AST_TY_STRING_ARRAY2: case AST_TY_STRING_ARRAY3:
        case AST_TY_REF_ARRAY: case AST_TY_REF_ARRAY2: case AST_TY_REF_ARRAY3:
            return 1;
        default:
            return 0;
    }
}

static int sema_anno_kind_from_desc(const char *d) {
    if (!d || !d[0]) return -1;
    if (d[0] == '[') {
        int dims = 0;
        while (d[dims] == '[') dims++;
        if (dims >= 3) return AST_TY_REF_ARRAY3;
        if (d[dims] == '[') return dims == 1 ? AST_TY_REF_ARRAY2 : AST_TY_REF_ARRAY3;
        int base = d[dims];
        if (dims == 1) {
            switch (base) {
                case 'Z': return AST_TY_BOOL_ARRAY;
                case 'B': return AST_TY_BYTE_ARRAY;
                case 'C': return AST_TY_CHAR_ARRAY;
                case 'S': return AST_TY_SHORT_ARRAY;
                case 'I': return AST_TY_INT_ARRAY;
                case 'J': return AST_TY_LONG_ARRAY;
                case 'F': return AST_TY_FLOAT_ARRAY;
                case 'D': return AST_TY_DOUBLE_ARRAY;
                case 'L': return AST_TY_REF_ARRAY;
                default: return -1;
            }
        }
        return AST_TY_REF_ARRAY2;
    }
    switch (d[0]) {
        case 'Z': return AST_TY_BOOL;
        case 'B': return AST_TY_BYTE;
        case 'C': return AST_TY_CHAR;
        case 'S': return AST_TY_SHORT;
        case 'I': return AST_TY_INT;
        case 'J': return AST_TY_LONG;
        case 'F': return AST_TY_FLOAT;
        case 'D': return AST_TY_DOUBLE;
        case 'L': return AST_TY_OBJECT;
        default: return -1;
    }
}

static int sema_anno_elem_expected(Sema *S, AstAnno *a, const char *ename) {
    if (!a || !ename) return -1;
    AstClass *tc = (AstClass *)ast_find_class(S->program, a->type_name);
    if (!tc) {
        /* 外部注解（Spring 等 jar 内 @interface）的元素类型需读 class 文件方
           法描述符；否则无法识别 `classes = X.class` 这类数组元素的单值简写，
           会错误编码成单值 'c' 而非数组 '['。 */
        char bin[256];
        size_t n = strlen(a->type_name ? a->type_name : "");
        if (n > 0 && n < sizeof(bin)) {
            for (size_t i = 0; i <= n; i++)
                bin[i] = a->type_name[i] == '.' ? '/' : a->type_name[i];
            /* Symtab 缓存：外部注解类至多解析一次 */
            const ClassFile *cf = symtab_external_cf(bin, S->classpath);
            if (cf) {
                int kind = -1;
                for (uint16_t i = 0; i < cf->methods_count && kind < 0; i++) {
                    const MethodInfo *m = &cf->methods[i];
                    const char *mn = cf_utf8(cf, m->name_index);
                    if (!mn || strcmp(mn, ename) != 0) continue;
                    const char *desc = cf_utf8(cf, m->desc_index);
                    if (desc && desc[0] == '(') {
                        const char *rp = strchr(desc, ')');
                        if (rp) kind = sema_anno_kind_from_desc(rp + 1);
                    }
                }
                if (kind >= 0) return kind;
            }
        }
        return -1;
    }
    for (int i = 0; i < tc->method_count; i++) {
        AstMethod *m = &tc->methods[i];
        if (m->name && !strcmp(m->name, ename))
            return (int)m->return_type.kind;
    }
    return -1;
}

static int sema_eval_anno_value_ex(Sema *S, AstAnnoValue *v, int expected);

static void sema_anno_apply_targets(Sema *S, AstAnno *a) {
    a->type_use = 0;
    a->decl_use = 1;
    AstClass *tc = (AstClass *)ast_find_class(S->program, a->type_name);
    if (!tc) return;
    AstAnno *target = NULL;
    for (int i = 0; i < tc->anno_count; i++) {
        AstAnno *meta = tc->anno_list[i];
        if (meta && !strcmp(sema_anno_last_seg(meta->type_name), "Target")) {
            target = meta;
            break;
        }
    }
    if (!target) return;
    int saw = 0, decl = 0, type_use = 0;
    for (int k = 0; k < target->elem_count; k++) {
        AstAnnoValue *v = target->elems[k].value;
        if (!v) continue;
        AstAnnoValue *items[32];
        int n = 0;
        if (v->kind == 13 && v->item_count > 0) {
            for (int j = 0; j < v->item_count && n < 32; j++)
                if (v->items[j]) items[n++] = v->items[j];
        } else {
            items[n++] = v;
        }
        for (int j = 0; j < n; j++) {
            const char *nm = items[j]->name;
            if (!nm && items[j]->expr)
                sema_anno_expr_enum_name(items[j]->expr, (char **)&nm);
            if (!nm) continue;
            saw = 1;
            if (!strcmp(nm, "TYPE_USE")) type_use = 1;
            else if (!strcmp(nm, "TYPE_PARAMETER")) {
                /* 类型形参注解没有可挂载的字段/方法属性；不混入声明注解。 */
            } else {
                decl = 1;
            }
        }
    }
    if (saw) {
        a->decl_use = decl;
        a->type_use = type_use;
    }
}

static const char *sema_repeatable_container(Sema *S, const AstAnno *a) {
    AstClass *tc = (AstClass *)ast_find_class(S->program, a->type_name);
    if (tc) {
        for (int i = 0; i < tc->anno_count; i++) {
            AstAnno *meta = tc->anno_list[i];
            if (!meta || strcmp(sema_anno_last_seg(meta->type_name), "Repeatable"))
                continue;
            for (int k = 0; k < meta->elem_count; k++) {
                AstAnnoValue *v = meta->elems[k].value;
                if (v && v->kind == 10 && v->str) return v->str;
            }
        }
        return NULL;
    }
    int retention = -2;
    char rep[192];
    rep[0] = 0;
    if (sema_anno_meta_external(S, a->type_name, &retention, rep, sizeof(rep)) &&
        rep[0]) {
        return sema_intern(S, rep);
    }
    return NULL;
}

static int sema_expand_repeatable(Sema *S, AstAnno ***list, int *count) {
    if (!list || !*list || !count || *count < 2) return 0;
    int used[64] = {0};
    for (int i = 0; i < *count && i < 64; i++) {
        AstAnno *first = (*list)[i];
        if (!first || used[i] || first->visibility < 0) continue;
        int idx[64], n = 1;
        idx[0] = i;
        for (int j = i + 1; j < *count && n < 64; j++) {
            AstAnno *other = (*list)[j];
            if (other && other->visibility >= 0 && other->type_name &&
                first->type_name &&
                !strcmp(other->type_name, first->type_name)) {
                idx[n++] = j;
            }
        }
        if (n < 2) continue;
        for (int k = 0; k < n; k++) used[idx[k]] = 1;

        const char *container = sema_repeatable_container(S, first);
        if (!container) {
            /* 外部注解的 @Repeatable 元数据暂不解析；保持既有宽松行为。 */
            if (!ast_find_class(S->program, first->type_name)) continue;
            fail_at(S, first->line, first->col,
                    "repeated annotation is not marked @Repeatable");
            return -1;
        }

        AstAnnoValue **vals = calloc((size_t)n, sizeof(*vals));
        AstAnnoElem *elem = calloc(1, sizeof(*elem));
        AstAnno *ca = calloc(1, sizeof(*ca));
        if (!vals || !elem || !ca) {
            free(vals); free(elem); free(ca);
            fail_at(S, first->line, first->col, "out of memory");
            return -1;
        }
        for (int k = 0; k < n; k++) {
            AstAnnoValue *av = calloc(1, sizeof(*av));
            if (!av) { fail_at(S, first->line, first->col, "out of memory"); return -1; }
            av->kind = 12;
            av->anno = (*list)[idx[k]];
            vals[k] = av;
            (*list)[idx[k]]->decl_use = 0;
            (*list)[idx[k]]->type_use = 0;
        }
        elem->name = dup_text("value");
        elem->value = calloc(1, sizeof(AstAnnoValue));
        if (!elem->name || !elem->value) {
            fail_at(S, first->line, first->col, "out of memory");
            return -1;
        }
        elem->value->kind = 13;
        elem->value->items = vals;
        elem->value->item_count = n;
        ca->type_name = dup_text(container);
        ca->elems = elem;
        ca->elem_count = 1;
        ca->line = first->line;
        ca->col = first->col;
        ca->visibility = sema_anno_visibility(S, ca);
        sema_anno_apply_targets(S, ca);

        AstAnno **grown = realloc(*list, (size_t)(*count + 1) * sizeof(*grown));
        if (!grown) {
            fail_at(S, first->line, first->col, "out of memory");
            return -1;
        }
        *list = grown;
        (*list)[(*count)++] = ca;
    }
    return 0;
}

static int sema_eval_anno_list(Sema *S, AstAnno **list, int count) {
    for (int i = 0; i < count; i++) {
        AstAnno *a = list ? list[i] : NULL;
        if (!a) continue;
        a->visibility = sema_anno_visibility(S, a);
        int ok = 1;
        for (int k = 0; k < a->elem_count; k++) {
            int exp = sema_anno_elem_expected(S, a, a->elems[k].name);
            if (!sema_eval_anno_value_ex(S, a->elems[k].value, exp)) {
                ok = 0;
                break;
            }
        }
        if (!ok) a->visibility = -1;
        sema_anno_apply_targets(S, a);
    }
    return 0;
}

static int sema_enum_field_desc(Sema *S, const char *owner, const char *name,
                                char **out_desc) {
    if (!owner || !name) return 0;
    AstClass *lc = (AstClass *)ast_find_class(S->program, owner);
    if (lc) {
        for (int i = 0; i < lc->field_count; i++) {
            if (!strcmp(lc->fields[i].name, name) &&
                lc->fields[i].is_enum_constant) {
                size_t n = strlen(owner) + 3;
                char *d = malloc(n);
                if (!d) return 0;
                snprintf(d, n, "L%s;", owner);
                *out_desc = d;
                return 1;
            }
        }
        return 0;
    }
    ExternalFieldHit fh;
    if (resolve_external_field(S, owner, name, &fh) == 0) {
        int is_enum = (fh.flags & 0x4000u) != 0;
        char *d = is_enum && fh.desc ? dup_text(fh.desc) : NULL;
        external_field_hit_free(&fh);
        if (d) {
            *out_desc = d;
            return 1;
        }
    }
    /* 平台 rt 可能缺少元注解枚举的 class 文件：按名字兜底 */
    const char *olast = sema_anno_last_seg(owner);
    if (!strcmp(olast, "RetentionPolicy") || !strcmp(olast, "ElementType")) {
        char buf[128];
        snprintf(buf, sizeof(buf), "Ljava/lang/annotation/%s;", olast);
        *out_desc = dup_text(buf);
        return *out_desc != NULL;
    }
    return 0;
}

/* 编译期 String 常量：注解值（如 @Bean(name = DEFAULT_..._NAME)）支持 static final String 常量字段。 */
static const char *sema_static_string_const(Sema *S, const char *owner, const char *name, int depth) {
    if (!owner || !name || depth > 8) return NULL;
    FieldRef fr;
    if (!field_lookup(S, owner, name, &fr)) return NULL;
    if (!fr.field->is_static || !fr.field->is_final || !fr.field->init) return NULL;
    AstExpr *init = fr.field->init;
    if (init->kind == AST_EX_STRING && init->u.string) return init->u.string;
    if (init->kind == AST_EX_NAME && init->u.name.name) {
        const char *o = init->u.name.owner ? init->u.name.owner : fr.owner->name;
        return sema_static_string_const(S, o, init->u.name.name, depth + 1);
    }
    if (init->kind == AST_EX_FIELD && init->u.field.name) {
        const char *o = init->u.field.decl_owner ? init->u.field.decl_owner : fr.owner->name;
        return sema_static_string_const(S, o, init->u.field.name, depth + 1);
    }
    return NULL;
}

static const char *sema_lookup_static_string_const(Sema *S, const char *owner, const char *name) {
    const char *r = sema_static_string_const(S, owner, name, 0);
    if (r) return r;
    if (!S->cls || !S->cls->name) return NULL;
    char buf[512];
    strncpy(buf, S->cls->name, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (;;) {
        if (strcmp(buf, owner ? owner : "") != 0) {
            r = sema_static_string_const(S, buf, name, 0);
            if (r) return r;
        }
        char *d = strrchr(buf, '$');
        if (!d) break;
        *d = 0;
    }
    return NULL;
}

static int sema_eval_anno_value_inner(Sema *S, AstAnnoValue *v, int expected) {
    if (!v) return 0;
    if (v->kind == 12) {
        if (!v->anno) return 0;
        AstAnno **one = &v->anno;
        sema_eval_anno_list(S, one, 1);
        return v->anno->visibility >= 0;
    }
    if (v->kind == 13) {
        int ee = sema_anno_array_elem_kind(expected);
        for (int i = 0; i < v->item_count; i++) {
            if (!sema_eval_anno_value_ex(S, v->items[i], ee)) return 0;
        }
        return 1;
    }
    if (v->kind != 0 || !v->expr) return 1;
    AstExpr *e = v->expr;
    if (e->kind == AST_EX_CLASS_LIT && e->u.class_lit.binary_name) {
        v->kind = 10;
        v->str = e->u.class_lit.binary_name;
        return 1;
    }
    if (e->kind == AST_EX_STRING && e->u.string) {
        v->kind = 9;
        v->str = e->u.string;
        return 1;
    }
    if (e->kind == AST_EX_FLOAT) {
        v->kind = 7;
        v->d = (double)e->u.float_value;
        return 1;
    }
    if (e->kind == AST_EX_DOUBLE) {
        v->kind = 8;
        v->d = e->u.double_value;
        return 1;
    }
    if (e->kind == AST_EX_NEG && e->u.operand &&
        e->u.operand->kind == AST_EX_FLOAT) {
        v->kind = 7;
        v->d = -(double)e->u.operand->u.float_value;
        return 1;
    }
    if (e->kind == AST_EX_NEG && e->u.operand &&
        e->u.operand->kind == AST_EX_DOUBLE) {
        v->kind = 8;
        v->d = -e->u.operand->u.double_value;
        return 1;
    }
    if (resolve_expr(S, e) != 0) return 0;
    if (e->kind == AST_EX_FIELD || e->kind == AST_EX_NAME) {
        if (e->kind == AST_EX_FIELD && e->u.field.is_static) {
            const char *owner = e->u.field.decl_owner;
            if (!owner && e->u.field.object &&
                e->u.field.object->kind == AST_EX_NAME)
                owner = e->u.field.object->u.name.name;
            char *desc = NULL;
            if (sema_enum_field_desc(S, owner, e->u.field.name, &desc)) {
                v->kind = 11;
                v->str = desc;
                v->name = e->u.field.name;
                return 1;
            }
        }
        if (e->kind == AST_EX_NAME && e->u.name.is_field == 1) {
            char *desc = NULL;
            if (sema_enum_field_desc(S, e->u.name.owner, e->u.name.name, &desc)) {
                v->kind = 11;
                v->str = desc;
                v->name = e->u.name.name;
                return 1;
            }
        }
        const char *sowner = NULL, *sname = NULL;
        if (e->kind == AST_EX_FIELD && e->u.field.is_static) {
            sowner = e->u.field.decl_owner;
            if (!sowner && e->u.field.object &&
                e->u.field.object->kind == AST_EX_NAME)
                sowner = e->u.field.object->u.name.name;
            sname = e->u.field.name;
        } else if (e->kind == AST_EX_NAME && e->u.name.is_field == 1) {
            sowner = e->u.name.owner;
            sname = e->u.name.name;
        }
        if (sowner && sname) {
            const char *sc = sema_lookup_static_string_const(S, sowner, sname);
            if (sc) {
                v->kind = 9;
                v->str = dup_text(sc);
                return v->str != NULL;
            }
            ExternalFieldHit sfh;
            if (resolve_external_field(S, sowner, sname, &sfh) == 0) {
                if (sfh.const_str) {
                    v->kind = 9;
                    v->str = dup_text(sfh.const_str);
                    external_field_hit_free(&sfh);
                    return v->str != NULL;
                }
                external_field_hit_free(&sfh);
            }
        }
    }
    if (e->kind == AST_EX_CHAR) {
        ConstValue cv;
        if (!sema_const_value(S, e, &cv) || cv.kind != CONST_INT) return 0;
        v->kind = 4;
        v->i = cv.i;
        return 1;
    }
    if (e->kind != AST_EX_CLASS_LIT && e->kind != AST_EX_STRING) {
        ConstValue cv;
        if (sema_const_value(S, e, &cv)) {
            if (cv.kind == CONST_BOOL) {
                v->kind = 3;
                v->i = cv.i ? 1 : 0;
                return 1;
            }
            if (cv.kind == CONST_LONG) {
                v->kind = 2;
                v->i = cv.l;
                return 1;
            }
            if (cv.kind == CONST_INT) {
                int k = 1; /* 默认 I；按表达式类型细分 B/S/C */
                AstTypeRef et = e->ty;
                if (et.kind == AST_TY_BYTE) { k = 5; v->i = (int8_t)cv.i; }
                else if (et.kind == AST_TY_SHORT) { k = 6; v->i = (int16_t)cv.i; }
                else if (et.kind == AST_TY_CHAR) { k = 4; v->i = cv.i & 0xffff; }
                else if (et.kind == AST_TY_LONG) { k = 2; v->i = cv.i; }
                else v->i = cv.i;
                v->kind = k;
                return 1;
            }
        }
    }
    return 0;
}

static void sema_anno_wrap_single_as_array(AstAnnoValue *v) {
    if (!v || v->kind == 13) return;
    AstAnnoValue *item = calloc(1, sizeof(*item));
    AstAnnoValue **items = calloc(1, sizeof(*items));
    if (!item || !items) { free(item); free(items); return; }
    *item = *v;
    memset(v, 0, sizeof(*v));
    v->kind = 13;
    items[0] = item;
    v->items = items;
    v->item_count = 1;
}

static int sema_eval_anno_value_ex(Sema *S, AstAnnoValue *v, int expected) {
    int ok = sema_eval_anno_value_inner(S, v, expected);
    if (ok && v) {
        if (sema_anno_is_array_kind(expected) && v->kind != 13) {
            /* JLS 9.7.1：数组型注解元素允许单值简写，但 class 文件必须写成
               element_value array ('[') 包裹单个元素，不能直接写标量。 */
            int ee = sema_anno_array_elem_kind(expected);
            if (ee >= 0) sema_anno_apply_expected(v, ee);
            sema_anno_wrap_single_as_array(v);
        } else {
            sema_anno_apply_expected(v, expected);
        }
    }
    return ok;
}

/* ---------- P2.6 record 语义：字段 / 访问器 / 规范构造器 / equals/hashCode/toString ---------- */

static AstExpr *rec_expr(AstExprKind k, int line, int col) {
    AstExpr *e = ast_alloc_expr();
    if (!e) return NULL;
    e->kind = k;
    e->line = line;
    e->col = col;
    e->ty = ast_ty_builtin(AST_TY_VOID);
    return e;
}

static AstExpr *rec_name_expr(const char *name, int line, int col) {
    AstExpr *e = rec_expr(AST_EX_NAME, line, col);
    if (!e) return NULL;
    e->u.name.name = dup_text(name);
    if (!e->u.name.name) { free(e); return NULL; }
    return e;
}

static AstExpr *rec_int_expr(int32_t v, int line, int col) {
    AstExpr *e = rec_expr(AST_EX_INT, line, col);
    if (e) e->u.int_value = v;
    return e;
}

static AstExpr *rec_bool_expr(int v, int line, int col) {
    AstExpr *e = rec_expr(AST_EX_BOOL, line, col);
    if (e) e->u.int_value = v ? 1 : 0;
    return e;
}

static AstExpr *rec_str_expr(const char *s, int line, int col) {
    AstExpr *e = rec_expr(AST_EX_STRING, line, col);
    if (!e) return NULL;
    e->u.string = dup_text(s ? s : "");
    if (!e->u.string) { free(e); return NULL; }
    return e;
}

static AstExpr *rec_null_expr(int line, int col) {
    return rec_expr(AST_EX_NULL, line, col);
}

static AstExpr *rec_field_expr(AstExpr *obj, const char *name,
                               AstTypeRef ty, int line, int col) {
    AstExpr *e = rec_expr(AST_EX_FIELD, line, col);
    if (!e) return NULL;
    e->u.field.object = obj;
    e->u.field.name = dup_text(name);
    e->ty = ty;
    if (!e->u.field.name) { free(e); return NULL; }
    return e;
}

static AstExpr *rec_this_field(const char *name, AstTypeRef ty,
                               int line, int col) {
    AstExpr *th = rec_name_expr("this", line, col);
    if (!th) return NULL;
    return rec_field_expr(th, name, ty, line, col);
}

static AstExpr *rec_bin_expr(AstBinOp op, AstExpr *l, AstExpr *r,
                             int line, int col) {
    AstExpr *e = rec_expr(AST_EX_BIN, line, col);
    if (!e) return NULL;
    e->u.bin.op = op;
    e->u.bin.lhs = l;
    e->u.bin.rhs = r;
    return e;
}

static AstExpr *rec_cmp_expr(AstCmpOp op, AstExpr *l, AstExpr *r,
                             int line, int col) {
    AstExpr *e = rec_expr(AST_EX_CMP, line, col);
    if (!e) return NULL;
    e->u.cmp.op = op;
    e->u.cmp.lhs = l;
    e->u.cmp.rhs = r;
    return e;
}

static AstExpr *rec_logic_expr(AstLogicOp op, AstExpr *l, AstExpr *r,
                               int line, int col) {
    AstExpr *e = rec_expr(AST_EX_LOGIC, line, col);
    if (!e) return NULL;
    e->u.logic.op = op;
    e->u.logic.lhs = l;
    e->u.logic.rhs = r;
    return e;
}

static AstExpr *rec_cond_expr(AstExpr *c, AstExpr *a, AstExpr *b,
                              int line, int col) {
    AstExpr *e = rec_expr(AST_EX_COND, line, col);
    if (!e) return NULL;
    e->u.cond.cond = c;
    e->u.cond.then_expr = a;
    e->u.cond.else_expr = b;
    return e;
}

static AstExpr *rec_call_expr(AstExpr *recv, const char *name,
                              AstExpr **args, int arg_count,
                              int line, int col) {
    AstExpr *e = rec_expr(AST_EX_CALL, line, col);
    if (!e) return NULL;
    e->u.call.receiver = recv;
    e->u.call.name = dup_text(name);
    e->u.call.args = args;
    e->u.call.arg_count = arg_count;
    if (!e->u.call.name) { free(e); return NULL; }
    return e;
}

static AstExpr *rec_cast_expr(AstExpr *op, const char *type_name, AstTypeRef ty,
                              int line, int col) {
    AstExpr *e = rec_expr(AST_EX_CAST, line, col);
    if (!e) return NULL;
    e->u.typeop.operand = op;
    e->u.typeop.type_name = dup_text(type_name ? type_name : "int");
    e->ty = ty;
    if (!e->u.typeop.type_name) { free(e); return NULL; }
    return e;
}

static AstExpr *rec_instanceof_expr(AstExpr *op, const char *type_name,
                                    int line, int col) {
    AstExpr *e = rec_expr(AST_EX_INSTANCEOF, line, col);
    if (!e) return NULL;
    e->u.typeop.operand = op;
    e->u.typeop.type_name = dup_text(type_name);
    e->ty = ast_ty_builtin(AST_TY_BOOL);
    if (!e->u.typeop.type_name) { free(e); return NULL; }
    return e;
}

static AstStmt *rec_stmt_new(AstStmtKind kind, int line, int col) {
    AstStmt *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = kind;
    s->line = line;
    s->col = col;
    return s;
}

static int rec_method_append(AstClass *cl, AstMethod **out) {
    AstMethod *ms = realloc(cl->methods,
                            (size_t)(cl->method_count + 1) * sizeof(*ms));
    if (!ms) return -1;
    cl->methods = ms;
    AstMethod *m = &cl->methods[cl->method_count++];
    memset(m, 0, sizeof(*m));
    m->line = cl->line;
    m->col = cl->col;
    *out = m;
    return 0;
}

static int rec_method_has_params(const AstClass *cl, const char *name,
                                 int is_ctor, int param_count) {
    for (int i = 0; i < cl->method_count; i++) {
        const AstMethod *m = &cl->methods[i];
        if (m->is_ctor != is_ctor) continue;
        if (!m->name || !name) continue;
        if (strcmp(m->name, name) != 0) continue;
        if (param_count >= 0 && m->param_count != param_count) continue;
        return 1;
    }
    return 0;
}

static int rec_type_same(AstTypeRef a, AstTypeRef b) {
    if (a.kind != b.kind) return 0;
    if (a.kind == AST_TY_OBJECT || a.kind == AST_TY_REF_ARRAY ||
        a.kind == AST_TY_REF_ARRAY2 || a.kind == AST_TY_REF_ARRAY3) {
        if (!a.cls || !b.cls) return a.cls == b.cls;
        return strcmp(a.cls, b.cls) == 0;
    }
    return 1;
}

static int rec_is_primitive(AstType t) {
    switch (t) {
        case AST_TY_BYTE: case AST_TY_SHORT: case AST_TY_CHAR:
        case AST_TY_INT: case AST_TY_LONG: case AST_TY_FLOAT:
        case AST_TY_DOUBLE: case AST_TY_BOOL:
            return 1;
        default:
            return 0;
    }
}


static AstExpr *rec_hash_component(AstExpr *thisf, AstExpr *otherf,
                                   AstTypeRef ty, int line, int col) {
    (void)otherf;
    if (ty.kind == AST_TY_BOOL) {
        AstExpr *c = rec_cond_expr(thisf,
                                   rec_int_expr(1231, line, col),
                                   rec_int_expr(1237, line, col), line, col);
        return c;
    }
    if (rec_is_primitive(ty.kind)) {
        if (ty.kind == AST_TY_INT || ty.kind == AST_TY_BYTE ||
            ty.kind == AST_TY_SHORT || ty.kind == AST_TY_CHAR)
            return thisf;
        AstTypeRef it = ast_ty_builtin(AST_TY_INT);
        return rec_cast_expr(thisf, "int", it, line, col);
    }
    AstExpr *nul = rec_cmp_expr(AST_CMP_EQ, thisf, rec_null_expr(line, col),
                                line, col);
    AstExpr *call = rec_call_expr(thisf, "hashCode", NULL, 0, line, col);
    return rec_cond_expr(nul, rec_int_expr(0, line, col), call, line, col);
}

static int rec_add_stmt(AstBlock *b, AstStmt *s) {
    if (!s) return -1;
    AstStmt *items = realloc(b->items, (size_t)(b->count + 1) * sizeof(*items));
    if (!items) { free(s); return -1; }
    b->items = items;
    b->items[b->count++] = *s;
    free(s);
    return 0;
}

static int setup_record_class(Sema *S, AstClass *cl) {
    if (!cl || !cl->is_record) return 0;
    (void)S;
    int line = cl->line, col = cl->col;
    cl->is_final = 1;
    if (cl->is_nested) cl->is_static_nested = 1;
    free(cl->super_name);
    cl->super_name = dup_text("java/lang/Record");
    if (!cl->super_name) { fail_at(S, line, col, "out of memory"); return -1; }
    int rn = cl->record_param_count;
    AstParam *rps = cl->record_params;

    /* 1. 组件字段：private final */
    for (int i = 0; i < rn; i++) {
        int exists = 0;
        for (int k = 0; k < cl->field_count; k++) {
            if (!strcmp(cl->fields[k].name, rps[i].name)) exists = 1;
        }
        if (exists) continue;
        AstField *fs = realloc(cl->fields,
                               (size_t)(cl->field_count + 1) * sizeof(*fs));
        if (!fs) { fail_at(S, line, col, "out of memory"); return -1; }
        cl->fields = fs;
        AstField *f = &cl->fields[cl->field_count++];
        memset(f, 0, sizeof(*f));
        f->name = dup_text(rps[i].name);
        f->type = rps[i].type;
        f->is_static = 0;
        f->is_final = 1;
        f->access = AST_ACCESS_PRIVATE;
        f->line = line;
        f->col = col;
        if (!f->name) { fail_at(S, line, col, "out of memory"); return -1; }
    }

    /* 2. 组件访问器：public T name() { return this.name; } */
    for (int i = 0; i < rn; i++) {
        if (rec_method_has_params(cl, rps[i].name, 0, 0)) continue;
        AstMethod *m = NULL;
        if (rec_method_append(cl, &m) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        m->name = dup_text(rps[i].name);
        m->return_type = rps[i].type;
        m->access = AST_ACCESS_PUBLIC;
        AstExpr *fld = rec_this_field(rps[i].name, rps[i].type, line, col);
        AstStmt *ret = rec_stmt_new(AST_ST_RETURN, line, col);
        if (!m->name || !fld || !ret) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        ret->expr = fld;
        if (rec_add_stmt(&m->body, ret) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
    }

    /* 3. 规范构造器（或展开紧凑构造器） */
    int compact_idx = -1, canonical_idx = -1;
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        if (!m->is_ctor) continue;
        if (m->is_compact_ctor) { compact_idx = i; break; }
        if (m->param_count == rn) {
            int same = 1;
            for (int k = 0; k < rn; k++) {
                if (!rec_type_same(m->params[k].type, rps[k].type)) {
                    same = 0;
                    break;
                }
            }
            if (same) { canonical_idx = i; break; }
        }
    }
    if (compact_idx >= 0) {
        AstMethod *m = &cl->methods[compact_idx];
        m->is_compact_ctor = 0;
        if (rn > 0) {
            AstParam *ps = calloc((size_t)rn, sizeof(*ps));
            if (!ps) { fail_at(S, line, col, "out of memory"); return -1; }
            for (int k = 0; k < rn; k++) {
                ps[k].name = dup_text(rps[k].name);
                ps[k].type = rps[k].type;
                ps[k].annotations = rps[k].annotations;
                ps[k].anno_list = rps[k].anno_list;
                ps[k].anno_count = rps[k].anno_count;
            }
            m->params = ps;
            m->param_count = rn;
        }
        for (int k = 0; k < rn; k++) {
            AstExpr *rhs = rec_name_expr(rps[k].name, line, col);
            AstStmt *st = rec_stmt_new(AST_ST_FIELD_STORE, line, col);
            if (!rhs || !st) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
            st->name = dup_text(rps[k].name);
            st->object = rec_name_expr("this", line, col);
            st->expr = rhs;
            if (!st->name || !st->object ||
                rec_add_stmt(&m->body, st) != 0) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
        }
    } else if (canonical_idx < 0) {
        AstMethod *m = NULL;
        if (rec_method_append(cl, &m) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        m->name = dup_text("<init>");
        m->is_ctor = 1;
        m->return_type = ast_ty_builtin(AST_TY_VOID);
        m->access = cl->is_public ? AST_ACCESS_PUBLIC : AST_ACCESS_PACKAGE;
        if (!m->name) { fail_at(S, line, col, "out of memory"); return -1; }
        if (rn > 0) {
            m->params = calloc((size_t)rn, sizeof(*m->params));
            if (!m->params) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
            for (int k = 0; k < rn; k++) {
                m->params[k].name = dup_text(rps[k].name);
                m->params[k].type = rps[k].type;
                m->params[k].annotations = rps[k].annotations;
                m->params[k].anno_list = rps[k].anno_list;
                m->params[k].anno_count = rps[k].anno_count;
                if (!m->params[k].name) {
                    fail_at(S, line, col, "out of memory");
                    return -1;
                }
            }
            m->param_count = rn;
        }
        for (int k = 0; k < rn; k++) {
            AstExpr *rhs = rec_name_expr(rps[k].name, line, col);
            AstStmt *st = rec_stmt_new(AST_ST_FIELD_STORE, line, col);
            if (!rhs || !st) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
            st->name = dup_text(rps[k].name);
            st->object = rec_name_expr("this", line, col);
            st->expr = rhs;
            if (!st->name || !st->object ||
                rec_add_stmt(&m->body, st) != 0) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
        }
    }

    /* 4. equals(Object) */
    if (!rec_method_has_params(cl, "equals", 0, 1)) {
        AstMethod *m = NULL;
        if (rec_method_append(cl, &m) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        m->name = dup_text("equals");
        m->return_type = ast_ty_builtin(AST_TY_BOOL);
        m->access = AST_ACCESS_PUBLIC;
        m->params = calloc(1, sizeof(*m->params));
        if (!m->name || !m->params) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        m->param_count = 1;
        m->params[0].name = dup_text("o");
        m->params[0].type = ast_ty_object("java/lang/Object");
        if (!m->params[0].name) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        AstExpr *th = rec_name_expr("this", line, col);
        AstExpr *ov = rec_name_expr("o", line, col);
        AstStmt *s1 = rec_stmt_new(AST_ST_IF, line, col);
        AstStmt *s1ret = rec_stmt_new(AST_ST_RETURN, line, col);
        if (!th || !ov || !s1 || !s1ret) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        s1->expr = rec_cmp_expr(AST_CMP_EQ, th, ov, line, col);
        s1ret->expr = rec_bool_expr(1, line, col);
        rec_add_stmt(&s1->then_block, s1ret);
        if (rec_add_stmt(&m->body, s1) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        AstExpr *ov2 = rec_name_expr("o", line, col);
        AstExpr *inst = rec_instanceof_expr(ov2, cl->name, line, col);
        AstExpr *notinst = rec_expr(AST_EX_NOT, line, col);
        AstStmt *s2 = rec_stmt_new(AST_ST_IF, line, col);
        AstStmt *s2ret = rec_stmt_new(AST_ST_RETURN, line, col);
        if (!ov2 || !inst || !notinst || !s2 || !s2ret) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        notinst->u.operand = inst;
        notinst->ty = ast_ty_builtin(AST_TY_BOOL);
        s2->expr = notinst;
        s2ret->expr = rec_bool_expr(0, line, col);
        rec_add_stmt(&s2->then_block, s2ret);
        if (rec_add_stmt(&m->body, s2) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        AstTypeRef rty = ast_ty_object(cl->name);
        AstExpr *cast = rec_cast_expr(rec_name_expr("o", line, col),
                                      cl->name, rty, line, col);
        AstStmt *decl = rec_stmt_new(AST_ST_DECL, line, col);
        if (!cast || !decl) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        decl->type = rty;
        decl->name = dup_text("other");
        decl->expr = cast;
        if (!decl->name || rec_add_stmt(&m->body, decl) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        AstExpr *all = NULL;
        for (int k = 0; k < rn; k++) {
            AstExpr *a = rec_this_field(rps[k].name, rps[k].type, line, col);
            AstExpr *b = rec_field_expr(rec_name_expr("other", line, col),
                                        rps[k].name, rps[k].type, line, col);
            AstExpr *eq = NULL;
            if (!a || !b) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
            if (rec_is_primitive(rps[k].type.kind)) {
                eq = rec_cmp_expr(AST_CMP_EQ, a, b, line, col);
            } else if (rps[k].type.kind == AST_TY_REF_ARRAY ||
                       rps[k].type.kind == AST_TY_REF_ARRAY2 ||
                       rps[k].type.kind == AST_TY_REF_ARRAY3 ||
                       rps[k].type.kind == AST_TY_INT_ARRAY ||
                       rps[k].type.kind == AST_TY_STRING_ARRAY ||
                       rps[k].type.kind == AST_TY_BOOL_ARRAY) {
                eq = rec_cmp_expr(AST_CMP_EQ, a, b, line, col);
            } else {
                AstExpr *refeq = rec_cmp_expr(AST_CMP_EQ, a, b, line, col);
                AstExpr *nn = rec_cmp_expr(AST_CMP_NE, a,
                                           rec_null_expr(line, col), line, col);
                AstExpr **args = calloc(1, sizeof(*args));
                if (!args) {
                    fail_at(S, line, col, "out of memory");
                    return -1;
                }
                args[0] = b;
                AstExpr *call = rec_call_expr(a, "equals", args, 1, line, col);
                if (!refeq || !nn || !call) {
                    fail_at(S, line, col, "out of memory");
                    return -1;
                }
                eq = rec_logic_expr(AST_LOGI_OR, refeq,
                                    rec_logic_expr(AST_LOGI_AND, nn, call,
                                                   line, col),
                                    line, col);
            }
            all = all ? rec_logic_expr(AST_LOGI_AND, all, eq, line, col) : eq;
        }
        if (!all) all = rec_bool_expr(1, line, col);
        AstStmt *ret = rec_stmt_new(AST_ST_RETURN, line, col);
        if (!all || !ret) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        ret->expr = all;
        if (rec_add_stmt(&m->body, ret) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
    }

    /* 5. hashCode() */
    if (!rec_method_has_params(cl, "hashCode", 0, 0)) {
        AstMethod *m = NULL;
        if (rec_method_append(cl, &m) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        m->name = dup_text("hashCode");
        m->return_type = ast_ty_builtin(AST_TY_INT);
        m->access = AST_ACCESS_PUBLIC;
        if (!m->name) { fail_at(S, line, col, "out of memory"); return -1; }
        AstStmt *decl = rec_stmt_new(AST_ST_DECL, line, col);
        if (!decl) { fail_at(S, line, col, "out of memory"); return -1; }
        decl->type = ast_ty_builtin(AST_TY_INT);
        decl->name = dup_text("result");
        decl->expr = rec_int_expr(1, line, col);
        if (!decl->name || rec_add_stmt(&m->body, decl) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        for (int k = 0; k < rn; k++) {
            AstExpr *fld = rec_this_field(rps[k].name, rps[k].type,
                                          line, col);
            AstExpr *h = rec_hash_component(fld, NULL, rps[k].type,
                                            line, col);
            AstExpr *res = rec_name_expr("result", line, col);
            AstExpr *m31 = rec_bin_expr(AST_OP_MUL, rec_int_expr(31, line, col),
                                        res, line, col);
            AstExpr *add = rec_bin_expr(AST_OP_ADD, m31, h, line, col);
            AstStmt *st = rec_stmt_new(AST_ST_ASSIGN, line, col);
            if (!fld || !h || !res || !m31 || !add || !st) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
            st->name = dup_text("result");
            st->expr = add;
            st->type = ast_ty_builtin(AST_TY_INT);
            if (!st->name || rec_add_stmt(&m->body, st) != 0) {
                fail_at(S, line, col, "out of memory");
                return -1;
            }
        }
        AstStmt *ret = rec_stmt_new(AST_ST_RETURN, line, col);
        if (!ret) { fail_at(S, line, col, "out of memory"); return -1; }
        ret->expr = rec_name_expr("result", line, col);
        if (!ret->expr || rec_add_stmt(&m->body, ret) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
    }

    /* 6. toString() */
    if (!rec_method_has_params(cl, "toString", 0, 0)) {
        AstMethod *m = NULL;
        if (rec_method_append(cl, &m) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        m->name = dup_text("toString");
        m->return_type = ast_ty_object("java/lang/String");
        m->access = AST_ACCESS_PUBLIC;
        if (!m->name) { fail_at(S, line, col, "out of memory"); return -1; }
        const char *last = cl->name;
        for (const char *q = cl->name; *q; q++)
            if (*q == '/' || *q == '$') last = q + 1;
        char head[256];
        snprintf(head, sizeof(head), "%s[", last);
        AstExpr *acc = rec_str_expr(head, line, col);
        if (!acc) { fail_at(S, line, col, "out of memory"); return -1; }
        for (int k = 0; k < rn; k++) {
            char pre[192];
            snprintf(pre, sizeof(pre), "%s%s=", k > 0 ? ", " : "",
                     rps[k].name);
            acc = rec_bin_expr(AST_OP_ADD, acc,
                               rec_str_expr(pre, line, col), line, col);
            AstExpr *fld = rec_this_field(rps[k].name, rps[k].type,
                                          line, col);
            AstExpr *sv = fld;
            int is_string_ty = rps[k].type.kind == AST_TY_STRING ||
                (rps[k].type.kind == AST_TY_OBJECT && rps[k].type.cls &&
                 strcmp(rps[k].type.cls, "java/lang/String") == 0);
            if (!rec_is_primitive(rps[k].type.kind) && !is_string_ty) {
                AstExpr *nul = rec_cmp_expr(AST_CMP_EQ, fld,
                                            rec_null_expr(line, col),
                                            line, col);
                AstExpr *call = rec_call_expr(fld, "toString", NULL, 0,
                                              line, col);
                sv = rec_cond_expr(nul, rec_str_expr("null", line, col),
                                   call, line, col);
            }
            acc = rec_bin_expr(AST_OP_ADD, acc, sv, line, col);
        }
        acc = rec_bin_expr(AST_OP_ADD, acc,
                           rec_str_expr("]", line, col), line, col);
        AstStmt *ret = rec_stmt_new(AST_ST_RETURN, line, col);
        if (!acc || !ret) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
        ret->expr = acc;
        if (rec_add_stmt(&m->body, ret) != 0) {
            fail_at(S, line, col, "out of memory");
            return -1;
        }
    }
    return 0;
}

static int normalize_class_annos(Sema *S, AstClass *cl) {
    if (!cl) return 0;
    sema_eval_anno_list(S, cl->anno_list, cl->anno_count);
    if (sema_expand_repeatable(S, &cl->anno_list, &cl->anno_count)) return -1;
    for (int i = 0; i < cl->field_count; i++) {
        sema_eval_anno_list(S, cl->fields[i].anno_list,
                            cl->fields[i].anno_count);
        if (sema_expand_repeatable(S, &cl->fields[i].anno_list,
                                   &cl->fields[i].anno_count))
            return -1;
    }
    for (int i = 0; i < cl->record_param_count; i++) {
        sema_eval_anno_list(S, cl->record_params[i].anno_list,
                            cl->record_params[i].anno_count);
        if (sema_expand_repeatable(S, &cl->record_params[i].anno_list,
                                   &cl->record_params[i].anno_count))
            return -1;
    }
    for (int i = 0; i < cl->method_count; i++) {
        AstMethod *m = &cl->methods[i];
        sema_eval_anno_list(S, m->anno_list, m->anno_count);
        if (sema_expand_repeatable(S, &m->anno_list, &m->anno_count))
            return -1;
        for (int k = 0; k < m->param_count; k++) {
            sema_eval_anno_list(S, m->params[k].anno_list,
                                m->params[k].anno_count);
            if (sema_expand_repeatable(S, &m->params[k].anno_list,
                                       &m->params[k].anno_count))
                return -1;
        }
        if (m->default_value)
            sema_eval_anno_value_ex(S, m->default_value,
                                    (int)m->return_type.kind);
    }
    return 0;
}

/* ---------- P2.4：桥方法合成 ---------- */
static const AstClass *sema_program_class(const AstProgram *p, const char *name) {
    if (!p || !name) return NULL;
    for (int i = 0; i < p->class_count; i++)
        if (p->classes[i].name && strcmp(p->classes[i].name, name) == 0)
            return &p->classes[i];
    return NULL;
}

static int sema_type_desc_eq(const AstTypeRef *a, const AstTypeRef *b) {
    char ba[128], bb[128];
    const char *da = ty_desc(*a, ba, sizeof(ba));
    const char *db = ty_desc(*b, bb, sizeof(bb));
    return da && db && strcmp(da, db) == 0;
}

static int sema_parse_src_arg_types(Sema *S, const char *text,
                                    const SemTypeVar *vars, int vn,
                                    AstTypeRef *out, int max) {
    /* 保留当前类/方法类型变量的 TT; 签名，不能擦成 Object。 */
    return sema_parse_src_args_ctx(S, text, vars, vn, NULL, out, max);
}
static __attribute__((unused)) int sema_parse_src_arg_types_unused(Sema *S, const char *text,
                                    const SemTypeVar *vars, int vn,
                                    AstTypeRef *out, int max) {
    if (!text || !out || max <= 0) return 0;
    int n = 0;
    const char *p = text;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *st = p;
        int depth = 0;
        while (*p) {
            if (*p == '<') depth++;
            else if (*p == '>') depth--;
            else if (*p == ',' && depth <= 0) break;
            p++;
        }
        char seg[512];
        size_t len = (size_t)(p - st);
        if (len >= sizeof(seg)) len = sizeof(seg) - 1;
        memcpy(seg, st, len);
        seg[len] = 0;
        const char *q = seg;
        char sbuf[512];
        size_t used = 0;
        sbuf[0] = 0;
        if (!sig_from_source(S, &q, vars, vn, sbuf, sizeof(sbuf), &used))
            break;
        memset(&out[n], 0, sizeof(out[n]));
        if (!generic_sig_parse_type(S, sbuf, NULL, NULL, &out[n], NULL))
            break;
        if (out[n].cls) out[n].cls = sema_intern(S, out[n].cls);
        n++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') p++;
    }
    return n;
}

static void sema_setup_bridge_for_owner(Sema *S, AstClass *cl,
                                        const AstClass *owner,
                                        const char *owner_args_text) {
    if (!cl || !owner) return;
    int has_args = owner_args_text && owner_args_text[0];
    ExtTypeMap map;
    memset(&map, 0, sizeof(map));
    if (has_args) {
        SemTypeVar ivars[64];
        int in = sema_collect_class_vars(S, owner, ivars, 64);
        if (in <= 0) return;
        AstTypeRef actuals[32];
        memset(actuals, 0, sizeof(actuals));
        SemTypeVar cvars[64];
        int cn = sema_collect_class_vars(S, cl, cvars, 64);
        int an = sema_parse_src_arg_types(S, owner_args_text, cvars, cn,
                                          actuals, 32);
        if (an <= 0) return;
        for (int i = 0; i < in; i++) {
            AstTypeRef at = (i < an) ? actuals[i] : ast_ty_object(ivars[i].erasure);
            ext_map_put(S, &map, ivars[i].name, at, 1);
        }
    }
    for (int mi = 0; mi < owner->method_count; mi++) {
        const AstMethod *im = &owner->methods[mi];
        if (!im || im->is_ctor || im->is_static ||
            im->is_bridge || !im->name) continue;
        /* 找当前类里对应的实现方法 */
        const AstMethod *cm = NULL;
        for (int ci = 0; ci < cl->method_count; ci++) {
            AstMethod *cand = &cl->methods[ci];
            if (cand->is_ctor || cand->is_static || cand->is_abstract ||
                cand->is_bridge || !cand->name) continue;
            if (strcmp(cand->name, im->name) != 0) continue;
            if (cand->param_count != im->param_count) continue;
            int match = 1;
            for (int k = 0; k < im->param_count; k++) {
                AstTypeRef sp = im->params[k].type;
                if (sp.sig && sp.sig[0]) {
                    AstTypeRef sub;
                    if (generic_sig_parse_type(S, sp.sig, &map, NULL,
                                               &sub, NULL))
                        sp = sub;
                }
                if (!sema_type_desc_eq(&cand->params[k].type, &sp)) {
                    match = 0;
                    break;
                }
            }
            if (match) { cm = cand; break; }
        }
        if (!cm) continue;
        char *bdesc = build_ast_descriptor(S, im);
        char *tdesc = build_ast_descriptor(S, cm);
        if (!bdesc || !tdesc) { free(bdesc); free(tdesc); continue; }
        int need = strcmp(bdesc, tdesc) != 0;
        if (!need) { free(bdesc); free(tdesc); continue; }
        free(bdesc);
        /* 检查是否已经生成过同名同参数个数的桥方法 */
        int dup = 0;
        for (int ci = 0; ci < cl->method_count; ci++) {
            AstMethod *cand = &cl->methods[ci];
            if (cand->is_bridge && cand->name &&
                strcmp(cand->name, cm->name) == 0 &&
                cand->param_count == cm->param_count) {
                /* 若参数类型也一致则确实重复 */
                int same = 1;
                for (int k = 0; k < cand->param_count; k++)
                    if (!sema_type_desc_eq(&cand->params[k].type,
                                           &im->params[k].type)) {
                        same = 0;
                        break;
                    }
                if (same) { dup = 1; break; }
            }
        }
        if (dup) { free(tdesc); continue; }

        char *tname = dup_text(cm->name);
        AstTypeRef tret = cm->return_type;
        int taccess = cm->access, tline = cm->line, tcol = cm->col;
        taccess = cm->access;
        int pc = cm->param_count;
        AstTypeRef *tparam_types = NULL;
        if (pc > 0) {
            tparam_types = calloc((size_t)pc, sizeof(AstTypeRef));
            if (!tparam_types) { free(tname); free(tdesc); continue; }
            for (int k = 0; k < pc; k++)
                tparam_types[k] = cm->params[k].type;
        }
        AstParam *bparams = NULL;
        AstExpr **bargs = NULL;
        if (pc > 0) {
            bparams = calloc((size_t)pc, sizeof(AstParam));
            bargs = calloc((size_t)pc, sizeof(AstExpr *));
        }
        AstExpr *call = calloc(1, sizeof(*call));
        if (!tname || !call || (pc > 0 && (!bparams || !bargs))) {
            free(tparam_types); free(bparams); free(bargs);
            free(call); free(tname); free(tdesc);
            continue;
        }
        call->kind = AST_EX_CALL;
        call->line = tline; call->col = tcol;
        call->u.call.receiver = calloc(1, sizeof(AstExpr));
        if (call->u.call.receiver) {
            call->u.call.receiver->kind = AST_EX_NAME;
            call->u.call.receiver->line = tline;
            call->u.call.receiver->col = tcol;
            call->u.call.receiver->ty = ast_ty_object(cl->name);
            call->u.call.receiver->u.name.name = dup_text("this");
        }
        call->u.call.name = dup_text(cm->name);
        call->u.call.desc = dup_text(tdesc);
        call->u.call.decl_owner = dup_text(cl->name);
        call->u.call.invoke_kind = AST_CALL_VIRTUAL;
        call->u.call.varargs_pack_from = -1;
        call->u.call.arg_count = pc;
        call->u.call.args = bargs;
        call->ty = tret;
        for (int k = 0; k < pc; k++) {
            char pn[32];
            snprintf(pn, sizeof(pn), "$bp%d", k);
            AstTypeRef bty = im->params[k].type;
            bty.sig = NULL;
            if (bparams) {
                bparams[k].type = bty;
                bparams[k].name = dup_text(pn);
            }
            AstExpr *arg = calloc(1, sizeof(AstExpr));
            if (arg) {
                arg->kind = AST_EX_NAME;
                arg->line = tline; arg->col = tcol;
                arg->ty = bty;
                arg->u.name.name = dup_text(pn);
            }
            if (arg && !sema_type_desc_eq(&bty, &tparam_types[k])) {
                AstExpr *cast = calloc(1, sizeof(AstExpr));
                if (cast) {
                    cast->kind = AST_EX_CAST;
                    cast->line = tline; cast->col = tcol;
                    cast->u.typeop.operand = arg;
                    if (tparam_types[k].kind == AST_TY_STRING)
                        cast->u.typeop.type_name = dup_text("java/lang/String");
                    else if (tparam_types[k].cls)
                        cast->u.typeop.type_name = dup_text(tparam_types[k].cls);
                    else {
                        char tb[32];
                        const char *td = ty_desc(tparam_types[k], tb, sizeof(tb));
                        if (td && td[0] == '[')
                            cast->u.typeop.type_name = dup_text(td);
                        else
                            cast->u.typeop.type_name =
                                dup_text("java/lang/Object");
                    }
                    cast->ty = tparam_types[k];
                    arg = cast;
                }
            }
            bargs[k] = arg;
        }
        free(tparam_types);
        AstStmt *ret = calloc(1, sizeof(*ret));
        if (ret) {
            ret->kind = im->return_type.kind == AST_TY_VOID ? AST_ST_EXPR
                                                            : AST_ST_RETURN;
            ret->line = tline; ret->col = tcol;
            ret->expr = call;
        }
        AstMethod *arr = realloc(cl->methods,
                                 (size_t)(cl->method_count + 1) * sizeof(AstMethod));
        if (!arr) {
            free(bparams);
            free(tname);
            free(tdesc);
            continue;
        }
        cl->methods = arr;
        AstMethod *bm = &cl->methods[cl->method_count++];
        memset(bm, 0, sizeof(*bm));
        bm->name = tname;
        bm->line = tline;
        bm->col = tcol;
        bm->return_type = im->return_type;
        bm->return_type.sig = NULL;
        bm->params = bparams;
        bm->param_count = pc;
        bm->is_static = 0;
        bm->access = taccess;
        bm->is_bridge = 1;
        bm->annotations = NULL;
        if (ret) {
            bm->body.items = ret;
            bm->body.count = 1;
        }
        free(tdesc);
    }
}

static int sema_parse_method_desc_types(Sema *S, const char *desc,
                                        AstTypeRef *params, int max,
                                        int *out_pc, AstTypeRef *out_ret) {
    if (!S || !desc || *desc != '(' || !out_pc || !out_ret) return 0;
    const char *p = desc + 1;
    int pc = 0;
    while (*p && *p != ')') {
        if (pc >= max) return 0;
        const char *before = p;
        params[pc] = ty_from_desc_at(S, &p);
        if (p == before) return 0;
        pc++;
    }
    if (*p != ')') return 0;
    p++;
    const char *before = p;
    *out_ret = ty_from_desc_at(S, &p);
    if (p == before) return 0;
    *out_pc = pc;
    return 1;
}

/* 外部泛型接口/父类的桥方法合成（例如 Iterator<Integer> 的 next()Object）。 */
static void sema_setup_bridge_external(Sema *S, AstClass *cl,
                                       const char *owner_name,
                                       const char *owner_args_text) {
    if (!cl || !owner_name) return;
    /* Symtab 缓存：外部接口/父类至多解析一次 */
    const ClassFile *cf = symtab_external_cf(owner_name, S->classpath);
    if (!cf) return;
    const char *csig = cf->signature_index ? cf_utf8(cf, cf->signature_index) : NULL;
    ExtTypeMap formals;
    memset(&formals, 0, sizeof(formals));
    int fn = csig ? generic_sig_collect_formals(csig, &formals) : 0;
    ExtTypeMap map;
    memset(&map, 0, sizeof(map));
    if (fn > 0) {
        SemTypeVar cvars[64];
        int cn = sema_collect_class_vars(S, cl, cvars, 64);
        AstTypeRef actuals[32];
        memset(actuals, 0, sizeof(actuals));
        int an = 0;
        if (owner_args_text && owner_args_text[0])
            an = sema_parse_src_arg_types(S, owner_args_text, cvars, cn,
                                          actuals, 32);
        if (an <= 0) {
            return;
        }
        for (int i = 0; i < fn; i++) {
            AstTypeRef at = (i < an) ? actuals[i]
                                     : ast_ty_object(sema_intern(S, "java/lang/Object"));
            ext_map_put(S, &map, formals.items[i].name, at, 1);
        }
    }

    for (int mi = 0; mi < cf->methods_count; mi++) {
        const MethodInfo *im = &cf->methods[mi];
        if (!im) continue;
        if (im->access_flags & (ACC_STATIC | ACC_PRIVATE | ACC_BRIDGE | 0x1000u))
            continue;
        const char *mname = cf_utf8(cf, im->name_index);
        const char *mdesc = cf_utf8(cf, im->desc_index);
        if (!mname || !mdesc || mname[0] == '<') continue;

        AstTypeRef erased_params[32];
        AstTypeRef erased_ret;
        int epc = 0;
        if (!sema_parse_method_desc_types(S, mdesc, erased_params, 32,
                                          &epc, &erased_ret))
            continue;

        /* 将 owner 泛型实参代入方法签名，得到特化后的参数/返回类型。 */
        AstTypeRef spec_params[32];
        AstTypeRef spec_ret = erased_ret;
        int have_spec = 0;
        const char *msig = im->signature_index ? cf_utf8(cf, im->signature_index) : NULL;
        if (msig && epc <= 32) {
            const char *p = msig;
            if (*p == '<') {
                int depth = 0;
                while (*p) {
                    if (*p == '<') depth++;
                    else if (*p == '>' && --depth == 0) { p++; break; }
                    p++;
                }
            }
            if (*p == '(') {
                p++;
                int ok = 1;
                for (int k = 0; k < epc; k++) {
                    const char *nxt = NULL;
                    if (!generic_sig_parse_type(S, p, &map, NULL,
                                                &spec_params[k], &nxt)) {
                        ok = 0;
                        break;
                    }
                    p = nxt;
                }
                if (ok && *p == ')') {
                    const char *nxt = NULL;
                    p++;
                    if (generic_sig_parse_type(S, p, &map, NULL,
                                               &spec_ret, &nxt))
                        have_spec = 1;
                    else
                        spec_ret = erased_ret;
                }
                if (!have_spec)
                    for (int k = 0; k < epc; k++) spec_params[k] = erased_params[k];
            } else {
                for (int k = 0; k < epc; k++) spec_params[k] = erased_params[k];
            }
        } else {
            for (int k = 0; k < epc; k++) spec_params[k] = erased_params[k];
        }
        if (!have_spec) spec_ret = erased_ret;

        const AstMethod *cm = NULL;
        for (int ci = 0; ci < cl->method_count; ci++) {
            AstMethod *cand = &cl->methods[ci];
            if (cand->is_ctor || cand->is_static || cand->is_abstract ||
                cand->is_bridge || !cand->name) continue;
            if (strcmp(cand->name, mname) != 0) continue;
            if (cand->param_count != epc) continue;
            int match = 1;
            for (int k = 0; k < epc; k++) {
                if (!sema_type_desc_eq(&cand->params[k].type, &spec_params[k])) {
                    match = 0;
                    break;
                }
            }
            if (match) { cm = cand; break; }
        }
        if (!cm) continue;
        char *tdesc = build_ast_descriptor(S, cm);
        if (!tdesc) continue;
        if (strcmp(tdesc, mdesc) == 0) { free(tdesc); continue; }
        int dup = 0;
        for (int ci = 0; ci < cl->method_count; ci++) {
            AstMethod *cand = &cl->methods[ci];
            if (!cand->is_bridge || !cand->name ||
                strcmp(cand->name, mname) != 0) continue;
            char *cd = build_ast_descriptor(S, cand);
            if (cd && strcmp(cd, mdesc) == 0) dup = 1;
            free(cd);
            if (dup) break;
        }
        if (dup) { free(tdesc); continue; }

        char *tname = dup_text(cm->name);
        int tline = cm->line, tcol = cm->col;
        int taccess = cm->access;
        int pc = epc;
        AstTypeRef *tparam_types = NULL;
        if (pc > 0) {
            tparam_types = calloc((size_t)pc, sizeof(AstTypeRef));
            if (!tparam_types) { free(tname); free(tdesc); continue; }
            for (int k = 0; k < pc; k++)
                tparam_types[k] = cm->params[k].type;
        }
        AstParam *bparams = pc > 0 ? calloc((size_t)pc, sizeof(AstParam)) : NULL;
        AstExpr **bargs = pc > 0 ? calloc((size_t)pc, sizeof(AstExpr *)) : NULL;
        AstExpr *call = calloc(1, sizeof(*call));
        if (!tname || !call || (pc > 0 && (!bparams || !bargs))) {
            free(tparam_types); free(bparams); free(bargs);
            free(call); free(tname); free(tdesc);
            continue;
        }
        call->kind = AST_EX_CALL;
        call->line = tline; call->col = tcol;
        call->u.call.receiver = calloc(1, sizeof(AstExpr));
        if (call->u.call.receiver) {
            call->u.call.receiver->kind = AST_EX_NAME;
            call->u.call.receiver->line = tline;
            call->u.call.receiver->col = tcol;
            call->u.call.receiver->ty = ast_ty_object(cl->name);
            call->u.call.receiver->u.name.name = dup_text("this");
        }
        call->u.call.name = dup_text(cm->name);
        call->u.call.desc = dup_text(tdesc);
        call->u.call.decl_owner = dup_text(cl->name);
        call->u.call.invoke_kind = AST_CALL_VIRTUAL;
        call->u.call.varargs_pack_from = -1;
        call->u.call.arg_count = pc;
        call->u.call.args = bargs;
        call->ty = cm->return_type;
        for (int k = 0; k < pc; k++) {
            char pn[32];
            snprintf(pn, sizeof(pn), "$bp%d", k);
            AstTypeRef bty = erased_params[k];
            bty.sig = NULL;
            if (bparams) {
                bparams[k].type = bty;
                bparams[k].name = dup_text(pn);
            }
            AstExpr *arg = calloc(1, sizeof(AstExpr));
            if (arg) {
                arg->kind = AST_EX_NAME;
                arg->line = tline; arg->col = tcol;
                arg->ty = bty;
                arg->u.name.name = dup_text(pn);
            }
            if (arg && !sema_type_desc_eq(&bty, &tparam_types[k])) {
                AstExpr *cast = calloc(1, sizeof(AstExpr));
                if (cast) {
                    cast->kind = AST_EX_CAST;
                    cast->line = tline; cast->col = tcol;
                    cast->u.typeop.operand = arg;
                    if (tparam_types[k].kind == AST_TY_STRING)
                        cast->u.typeop.type_name = dup_text("java/lang/String");
                    else if (tparam_types[k].cls)
                        cast->u.typeop.type_name = dup_text(tparam_types[k].cls);
                    else {
                        char tb[32];
                        const char *td = ty_desc(tparam_types[k], tb, sizeof(tb));
                        if (td && td[0] == '[')
                            cast->u.typeop.type_name = dup_text(td);
                        else
                            cast->u.typeop.type_name =
                                dup_text("java/lang/Object");
                    }
                    cast->ty = tparam_types[k];
                    arg = cast;
                }
            }
            bargs[k] = arg;
        }
        free(tparam_types);
        AstStmt *ret = calloc(1, sizeof(*ret));
        if (ret) {
            ret->kind = erased_ret.kind == AST_TY_VOID ? AST_ST_EXPR
                                                       : AST_ST_RETURN;
            ret->line = tline; ret->col = tcol;
            ret->expr = call;
        }
        AstMethod *arr = realloc(cl->methods,
                                 (size_t)(cl->method_count + 1) * sizeof(AstMethod));
        if (!arr) {
            free(bparams); free(tname); free(tdesc); free(ret);
            continue;
        }
        cl->methods = arr;
        AstMethod *bm = &cl->methods[cl->method_count++];
        memset(bm, 0, sizeof(*bm));
        bm->name = tname;
        bm->line = tline;
        bm->col = tcol;
        bm->return_type = erased_ret;
        bm->return_type.sig = NULL;
        bm->params = bparams;
        bm->param_count = pc;
        bm->is_static = 0;
        bm->access = taccess;
        bm->is_bridge = 1;
        if (ret) {
            bm->body.items = ret;
            bm->body.count = 1;
        }
        free(tdesc);
    }
}

static void setup_bridge_methods(Sema *S, AstProgram *program) {
    for (int ci = 0; ci < program->class_count; ci++) {
        AstClass *cl = &program->classes[ci];
        if (cl->is_interface || cl->is_annotation) continue;
        for (int k = 0; k < cl->iface_count; k++) {
            const char *iargs = (cl->iface_args && cl->iface_args[k])
                                    ? cl->iface_args[k] : NULL;
            const AstClass *ifc = sema_program_class(program, cl->ifaces[k]);
            if (ifc)
                sema_setup_bridge_for_owner(S, cl, ifc, iargs);
            else if (cl->ifaces[k])
                sema_setup_bridge_external(S, cl, cl->ifaces[k], iargs);
        }
        {
            const AstClass *sup = sema_program_class(program, cl->super_name);
            if (sup)
                sema_setup_bridge_for_owner(S, cl, sup, cl->super_args);
            else if (cl->super_name)
                sema_setup_bridge_external(S, cl, cl->super_name,
                                           cl->super_args);
        }
    }
}

static void normalize_decl_generics(Sema *S, AstProgram *program) {
    SemTypeVar cvars[128];
    SemTypeVar mvars[128];
    for (int ci = 0; ci < program->class_count; ci++) {
        AstClass *cl = &program->classes[ci];
        int cn = sema_collect_class_vars(S, cl, cvars, 128);
        for (int i = 0; i < cl->field_count; i++)
            norm_ast_type(S, &cl->fields[i].type, cvars, cn);
        for (int i = 0; i < cl->static_block_count; i++)
            norm_ast_block(S, &cl->static_blocks[i].block, cvars, cn);
        for (int i = 0; i < cl->instance_block_count; i++)
            norm_ast_block(S, &cl->instance_blocks[i].block, cvars, cn);
        for (int i = 0; i < cl->record_param_count; i++)
            norm_ast_type(S, &cl->record_params[i].type, cvars, cn);
        int has_gen_class = (cl->type_params && cl->type_params[0]) ||
                            (cl->super_args && cl->super_args[0]);
        for (int k = 0; k < cl->iface_count && !has_gen_class; k++)
            if (cl->iface_args && cl->iface_args[k] &&
                cl->iface_args[k][0]) has_gen_class = 1;
        if (has_gen_class) {
            char sbuf[4096];
            size_t used = 0;
            sbuf[0] = 0;
            if (cl->type_params && cl->type_params[0]) {
                build_formals_sig(S, cl->type_params, cvars, cn,
                                  sbuf, sizeof(sbuf));
                used = strlen(sbuf);
            }
            append_class_sig_args(S, sbuf, sizeof(sbuf), &used,
                                  cl->super_name, cl->super_args, cvars, cn);
            for (int k = 0; k < cl->iface_count; k++) {
                const char *in = cl->ifaces[k] ? cl->ifaces[k] :
                                 "java/lang/Object";
                const char *ia = cl->iface_args ? cl->iface_args[k] : NULL;
                append_class_sig_args(S, sbuf, sizeof(sbuf), &used,
                                      in, ia, cvars, cn);
            }
            cl->generic_sig = sema_intern(S, sbuf);
        }
        for (int i = 0; i < cl->method_count; i++) {
            AstMethod *m = &cl->methods[i];
            int mn = cn;
            memcpy(mvars, cvars, (size_t)cn * sizeof(mvars[0]));
            mn += sema_parse_type_vars(S, m->type_params, mvars + mn, 128 - mn);
            norm_ast_type(S, &m->return_type, mvars, mn);
            for (int k = 0; k < m->param_count; k++)
                norm_ast_type(S, &m->params[k].type, mvars, mn);
            norm_ast_block(S, &m->body, mvars, mn);
            int need_sig = (m->type_params && m->type_params[0]) ||
                           (m->return_type.sig && m->return_type.sig[0]);
            for (int k = 0; k < m->param_count && !need_sig; k++)
                if (m->params[k].type.sig && m->params[k].type.sig[0])
                    need_sig = 1;
            if (need_sig) {
                char sbuf[4096];
                size_t used = 0;
                sbuf[0] = 0;
                if (m->type_params && m->type_params[0]) {
                    build_formals_sig(S, m->type_params, mvars, mn,
                                      sbuf, sizeof(sbuf));
                    used = strlen(sbuf);
                }
                sig_append(sbuf, sizeof(sbuf), &used, "(");
                for (int k = 0; k < m->param_count; k++) {
                    char part[512];
                    if (build_type_sig(S, &m->params[k].type, mvars, mn,
                                       part, sizeof(part)))
                        sig_append(sbuf, sizeof(sbuf), &used, part);
                    else
                        sig_append(sbuf, sizeof(sbuf), &used, "Ljava/lang/Object;");
                }
                sig_append(sbuf, sizeof(sbuf), &used, ")");
                char ret[512];
                if (build_type_sig(S, &m->return_type, mvars, mn,
                                   ret, sizeof(ret)))
                    sig_append(sbuf, sizeof(sbuf), &used, ret);
                else
                    sig_append(sbuf, sizeof(sbuf), &used, "V");
                m->generic_sig = sema_intern(S, sbuf);
            }
        }
    }
}

int sema_analyze(AstProgram *program, const char *classpath) {
    if (!program) return -1;
    Sema S;
    memset(&S, 0, sizeof(S));
    S.src_name = program->src_name ? program->src_name : "<input>";
    S.program = program;
    /* 缂栬瘧鏈熺被璺緞 = 骞冲彴绫诲簱锛堟暀瀛?rt 鎴栨樉寮?--platform锛? 鐢ㄦ埛 -cp锛?       javac 鍚屾牱闅愬紡鍖呭惈骞冲彴绫诲簱锛屽惁鍒?java/lang 涓嬬殑鐖剁被涓庢垚鍛樻煡涓嶅埌銆?*/
    char *cpbuf = compiler_build_classpath(classpath);
    if (!cpbuf) return -1;
    S.classpath = cpbuf;

    /* JLS 6.5.5锛氬厛鎶婄畝鍗曞悕瑙ｆ瀽鎴愪簩杩涘埗鍚嶏紝涔嬪悗鍏ㄦ祦绋嬪彧鐢ㄤ簩杩涘埗鍚?*/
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
        /* 类名 → classes 下标 的 O(1) 哈希（javac Symtab 的最小对应物）。
           键经名池驻留快照；sema 阶段类名不变，查找结果与线性 strcmp 一致。 */
        S.cls_hash = sym_index_new(S.class_count);
        if (S.cls_hash) {
            for (int i = 0; i < S.class_count; i++) {
                const char *nm = S.classes[i].decl->name;
                if (nm) sym_index_add(S.cls_hash, sym_name(nm), i);
            }
        }
    }

    /* 澹版槑渚ф硾鍨嬶細绫诲瀷鍙橀噺鍏堟寜鎿﹂櫎涓婄晫褰掍竴鍖栵紝鍚庣画妫€鏌ヤ笌鎻忚堪绗︽墠鏈変竴鑷寸被鍨嬨€?*/
    normalize_decl_generics(&S, program);
    for (int i = 0; i < program->class_count; i++) {
        if (setup_record_class(&S, &program->classes[i]) != 0) {
            locals_free(&S);
            for (int k = 0; k < S.class_count; k++) free(S.classes[k].ifaces);
            sym_index_free(S.cls_hash);
            free(S.classes);
            free(cpbuf);
            return -1;
        }
    }
    setup_anonymous_bases(&S, program);

    int rc = -1;
    if (check_class_table(&S, program) != 0) goto done;
    if (check_unit_visibility(&S, program) != 0) goto done;
    /* 鍏蜂綋绫诲繀椤诲疄鐜板叏閮ㄦ娊璞℃柟娉曪紙鍚帴鍙ｉ噷鐨勶級 */
    for (int i = 0; i < program->class_count; i++) {
        if (check_abstract_impl(&S, i) != 0) goto done;
        if (check_external_iface_impls(&S, i) != 0) goto done;
    }
    /* 瑕嗗啓杩斿洖绫诲瀷椤诲吋瀹癸紙鍚紩鐢ㄥ崗鍙橈級 */
    for (int i = 0; i < program->class_count; i++) {
        if (check_override_returns(&S, i) != 0) goto done;
    }
    /* 涓や釜鏃犲叧鐖舵帴鍙ｇ粰浜嗗悓绛惧悕鐨勯粯璁ゆ柟娉曟椂蹇呴』鑷繁瑕嗗啓锛圝LS 9.4.1.3锛?*/
    for (int i = 0; i < program->class_count; i++) {
        if (check_default_conflicts(&S, i) != 0) goto done;
    }
    /* 鏋勯€犲櫒閾惧繀椤诲厛瑙勮寖鍖栵細琛ラ粯璁ゆ瀯閫犲櫒銆佽ˉ闅愬紡 super()锛?       涔嬪悗 resolve/typecheck 灏辫兘鎶婃瀯閫犲櫒璋冪敤褰撴櫘閫氳鍙ュ鐞?*/
    for (int i = 0; i < program->class_count; i++) {
        if (normalize_ctors(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (setup_capture_class(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (setup_anonymous_outer(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (setup_inner_class(&S, &program->classes[i]) != 0) goto done;
    }
    for (int i = 0; i < program->class_count; i++) {
        if (pass_resolve(&S, &program->classes[i]) != 0) goto done;
        if (pass_typecheck(&S, &program->classes[i]) != 0) goto done;
        if (pass_returns(&S, &program->classes[i]) != 0) goto done;
        S.cls = &program->classes[i];
        if (normalize_class_annos(&S, &program->classes[i]) != 0) goto done;
    }
    setup_bridge_methods(&S, program);
    rc = S.failed ? -1 : 0;
    if (rc == 0) {
        if (sema_flush_accessors(&S) != 0) rc = -1;
    } else {
        sema_free_pending_accessors();
    }
done:
    locals_free(&S);
    for (int i = 0; i < S.class_count; i++) free(S.classes[i].ifaces);
    sym_index_free(S.cls_hash);
    free(S.classes);
    free(cpbuf);

    /* AstTypeRef.cls/sig 鍙兘浠嶆寚鍚?scratch锛涙妸鎵€鏈夋潈绉讳氦缁?AST锛岀瓑 lower
       瀹屾垚鍚庣敱 ast_free 閲婃斁锛岄伩鍏?sema 缁撴潫鍚?lower 璇诲埌鎮┖瀛楃涓层€?*/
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


