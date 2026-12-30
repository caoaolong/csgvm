#include "codegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    CG_FRAME_SWITCH,
    CG_FRAME_WHILE,
    CG_FRAME_DO,
    CG_FRAME_FOR,
    CG_FRAME_LABEL
} CgFrameKind;

typedef struct {
    CgFrameKind kind;
    const char **labels;
    int label_count;
    size_t *break_patches;
    int break_n;
    int break_cap;
    size_t *cont_patches;
    int cont_n;
    int cont_cap;
    long cont_target;  /* -1 表示 continue 目标稍后才确定 */
    size_t *yield_patches;
    int yield_n;
    int yield_cap;
} CgFrame;

#define CG_FRAME_MAX 64
static CgFrame cg_frames[CG_FRAME_MAX];
static int cg_frame_depth;

/* try-with-resources 活跃清理栈：return/break/continue 离开时先逆序 close */
typedef struct {
    const IrStmt *try_stmt;
    int frame_base; /* 进入该 TWR 时的控制帧深度 */
    int nest;       /* 嵌套序号：与 finally 清理统一比较内外层 */
} CgCleanup;
static CgCleanup cg_cleanups[32];
static int cg_cleanup_depth;

/* try/finally（含 synchronized 降糖）的 return/break/continue 越过 finally：
   在转移点记下待续转移并跳转到本 try 的 finally 副本桩，由桩执行 finally 后
   继续向更外层展开。桩位于本 try 异常处理器范围之外，finally 抛出的异常
   只由外层处理器接管，不会被本 try 的 catch/finally 重复捕获。 */
typedef struct CgPendingExit {
    int xkind;      /* 0=return 1=break 2=continue */
    int target_idx; /* break/continue 目标控制帧下标 */
    const char *label;
    int below_nest; /* 本 finally 的嵌套序号：继续展开只看更外层 */
    size_t patch;   /* 跳转到桩的 goto 占位 */
    struct CgPendingExit *next;
} CgPendingExit;

typedef struct {
    const IrStmt *try_stmt;
    int frame_base;
    int nest;
    int inactive; /* 正在发射本 finally 体：其中的转移不再触发自身 */
    CgPendingExit *pending;
} CgFinally;
static CgFinally cg_fins[32];
static int cg_fin_depth;
static int cg_nest_seq;

static int g_error;
static const char *g_src = "<input>";
static int g_line = 0;
static int g_col = 0;

static CgExceptionEntry *g_exc;
static int g_exc_n;
static int g_exc_cap;

static void type_error(const char *msg);

void cg_exc_reset(void) { g_exc_n = 0; }

void cg_exc_push(uint16_t start_pc, uint16_t end_pc, uint16_t handler_pc,
                 uint16_t catch_type) {
    if (g_exc_n >= g_exc_cap) {
        int cap = g_exc_cap ? g_exc_cap * 2 : 8;
        CgExceptionEntry *tmp = realloc(g_exc, (size_t)cap * sizeof(*tmp));
        if (!tmp) {
            type_error("out of memory");
            return;
        }
        g_exc = tmp;
        g_exc_cap = cap;
    }
    g_exc[g_exc_n].start_pc = start_pc;
    g_exc[g_exc_n].end_pc = end_pc;
    g_exc[g_exc_n].handler_pc = handler_pc;
    g_exc[g_exc_n].catch_type = catch_type;
    g_exc_n++;
}

const CgExceptionEntry *cg_exc_entries(int *count) {
    if (count) *count = g_exc_n;
    return g_exc;
}

void cg_reset_error(void) { g_error = 0; }
int cg_had_error(void) { return g_error; }
void cg_set_source(const char *src_name) {
    g_src = src_name ? src_name : "<input>";
}

static void type_error(const char *msg) {
    fprintf(stderr, "%s:%d:%d: error: %s\n", g_src, g_line, g_col, msg);
    g_error = 1;
}

void cg_error_at(int line, int col, const char *msg) {
    int saved_line = g_line;
    int saved_col = g_col;
    g_line = line;
    g_col = col;
    type_error(msg);
    g_line = saved_line;
    g_col = saved_col;
}

const IrMethod *cg_find_method(const IrProgram *program, const char *name) {
    if (!program || !name) return NULL;
    for (int i = 0; i < program->method_count; i++) {
        if (strcmp(program->methods[i].name, name) == 0) return &program->methods[i];
    }
    return NULL;
}

static int is_ref_type(IrType type) {
    return type == TY_STRING || type == TY_OBJECT || ir_is_array(type);
}

static IrType cg_array_type_of(IrType elem, const char *elem_cls, int dims) {
    if (dims >= 3) {
        switch (elem) {
            case TY_INT: return TY_INT_ARRAY3;
            case TY_LONG: return TY_LONG_ARRAY3;
            case TY_FLOAT: return TY_FLOAT_ARRAY3;
            case TY_DOUBLE: return TY_DOUBLE_ARRAY3;
            case TY_BYTE: return TY_BYTE_ARRAY3;
            case TY_CHAR: return TY_CHAR_ARRAY3;
            case TY_SHORT: return TY_SHORT_ARRAY3;
            case TY_BOOL: return TY_BOOL_ARRAY3;
            case TY_STRING: return TY_STRING_ARRAY3;
            case TY_OBJECT:
                if (elem_cls && strcmp(elem_cls, "java/lang/String") == 0)
                    return TY_STRING_ARRAY3;
                return TY_REF_ARRAY3;
            default: return TY_STRING_ARRAY3;
        }
    }
    if (dims >= 2) {
        switch (elem) {
            case TY_INT: return TY_INT_ARRAY2;
            case TY_LONG: return TY_LONG_ARRAY2;
            case TY_FLOAT: return TY_FLOAT_ARRAY2;
            case TY_DOUBLE: return TY_DOUBLE_ARRAY2;
            case TY_BYTE: return TY_BYTE_ARRAY2;
            case TY_CHAR: return TY_CHAR_ARRAY2;
            case TY_SHORT: return TY_SHORT_ARRAY2;
            case TY_BOOL: return TY_BOOL_ARRAY2;
            case TY_STRING: return TY_STRING_ARRAY2;
            case TY_OBJECT:
                if (elem_cls && strcmp(elem_cls, "java/lang/String") == 0)
                    return TY_STRING_ARRAY2;
                return TY_REF_ARRAY2;
            default: return TY_STRING_ARRAY2;
        }
    }
    switch (elem) {
        case TY_INT: return TY_INT_ARRAY;
        case TY_LONG: return TY_LONG_ARRAY;
        case TY_FLOAT: return TY_FLOAT_ARRAY;
        case TY_DOUBLE: return TY_DOUBLE_ARRAY;
        case TY_BYTE: return TY_BYTE_ARRAY;
        case TY_CHAR: return TY_CHAR_ARRAY;
        case TY_SHORT: return TY_SHORT_ARRAY;
        case TY_BOOL: return TY_BOOL_ARRAY;
        case TY_STRING: return TY_STRING_ARRAY;
        case TY_OBJECT:
            if (elem_cls && strcmp(elem_cls, "java/lang/String") == 0)
                return TY_STRING_ARRAY;
            return TY_REF_ARRAY;
        default: return TY_STRING_ARRAY;
    }
}

IrType cg_expr_type(const IrExpr *e, const IrProgram *program, const IrMethod *method) {
    if (!e) return TY_VOID;
    switch (e->kind) {
        case EX_INT:
        case EX_BITNOT:
            return TY_INT;
        case EX_LONG:
            return TY_LONG;
        case EX_FLOAT:
            return TY_FLOAT;
        case EX_DOUBLE:
            return TY_DOUBLE;
        case EX_NEG: {
            IrType t = cg_expr_type(e->u.operand, program, method);
            if (t == TY_LONG) return TY_LONG;
            if (t == TY_FLOAT) return TY_FLOAT;
            if (t == TY_DOUBLE) return TY_DOUBLE;
            return TY_INT;
        }
        case EX_BIN: {
            IrType lt = cg_expr_type(e->u.bin.lhs, program, method);
            if (e->u.bin.op == OP_SHL || e->u.bin.op == OP_SHR || e->u.bin.op == OP_USHR) {
                return lt == TY_LONG ? TY_LONG : TY_INT;
            }
            if (lt == TY_LONG) return TY_LONG;
            if (lt == TY_FLOAT) return TY_FLOAT;
            if (lt == TY_DOUBLE) return TY_DOUBLE;
            return TY_INT;
        }
        case EX_BOOL:
        case EX_NOT:
        case EX_LOGIC:
        case EX_CMP:
            return TY_BOOL;
        case EX_COND:
            return e->u.cond.type;
        case EX_INCDEC:
            return e->u.incdec.var_type;
        case EX_STRING:
            return TY_STRING;
        case EX_CLASS_LIT:
            return TY_OBJECT;
        case EX_CONCAT:
            return TY_STRING;
        case EX_LAMBDA:
            return TY_OBJECT;
        case EX_LOCAL:
            return e->local_type;   /* 解析期已确定 */
        case EX_NEW_ARRAY:
            return cg_array_type_of(e->u.new_array.elem_type,
                                    e->u.new_array.elem_cls,
                                    e->u.new_array.dims);
        case EX_ARRAY_INIT:
            return cg_array_type_of(e->u.array_init.elem_type,
                                    e->u.array_init.elem_cls,
                                    e->u.array_init.rank);
        case EX_ASSIGN:
            return e->u.assign.type;
        case EX_SWITCH:
            return e->u.switch_expr.type;
        case EX_ARRAY_LOAD:
            /* 非数组时返回 TY_VOID，由生成阶段报错 */
            return ir_element_type(cg_expr_type(e->u.at.array, program, method));
        case EX_ARRAY_LENGTH:
            return TY_INT;
        case EX_CALL: {
            if (e->u.call.desc) {
                const char *p = strchr(e->u.call.desc, ')');
                if (p) {
                    p++;
                    if (*p == 'V') return TY_VOID;
                    if (*p == 'I') return TY_INT;
                    if (*p == 'J') return TY_LONG;
                    if (*p == 'F') return TY_FLOAT;
                    if (*p == 'D') return TY_DOUBLE;
                    if (*p == 'B') return TY_BYTE;
                    if (*p == 'S') return TY_SHORT;
                    if (*p == 'Z') return TY_BOOL;
                    if (*p == 'C') return TY_CHAR;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'I')
                        return TY_INT_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'Z')
                        return TY_BOOL_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'B')
                        return TY_BYTE_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'C')
                        return TY_CHAR_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'S')
                        return TY_SHORT_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'J')
                        return TY_LONG_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'F')
                        return TY_FLOAT_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'D')
                        return TY_DOUBLE_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == '[' && p[3] == 'L')
                        return TY_STRING_ARRAY3;
                    if (*p == '[' && p[1] == '[' && p[2] == 'I') return TY_INT_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'Z') return TY_BOOL_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'B') return TY_BYTE_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'C') return TY_CHAR_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'S') return TY_SHORT_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'J') return TY_LONG_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'F') return TY_FLOAT_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'D') return TY_DOUBLE_ARRAY2;
                    if (*p == '[' && p[1] == '[' && p[2] == 'L') return TY_STRING_ARRAY2;
                    if (*p == '[' && p[1] == 'I') return TY_INT_ARRAY;
                    if (*p == '[' && p[1] == 'Z') return TY_BOOL_ARRAY;
                    if (*p == '[' && p[1] == 'B') return TY_BYTE_ARRAY;
                    if (*p == '[' && p[1] == 'C') return TY_CHAR_ARRAY;
                    if (*p == '[' && p[1] == 'S') return TY_SHORT_ARRAY;
                    if (*p == '[' && p[1] == 'J') return TY_LONG_ARRAY;
                    if (*p == '[' && p[1] == 'F') return TY_FLOAT_ARRAY;
                    if (*p == '[' && p[1] == 'D') return TY_DOUBLE_ARRAY;
                    if (*p == '[' && p[1] == 'L') return TY_STRING_ARRAY;
                    if (*p == 'L' && strncmp(p, "Ljava/lang/String;", 18) == 0)
                        return TY_STRING;
                    if (*p == 'L')
                        return TY_OBJECT;
                }
            }
            /* 泛型擦除描述符是 Object/上界，但 sema 已细化返回类型并在调用后
               插入 checkcast；打印、字符串拼接等上下文必须使用细化引用类型。 */
            if (e->u.call.checked_return_cls) {
                return strcmp(e->u.call.checked_return_cls,
                              "java/lang/String") == 0
                           ? TY_STRING
                           : TY_OBJECT;
            }
            const IrMethod *callee = cg_find_method(program, e->u.call.name);
            return callee ? callee->return_type : TY_INT;
        }
        case EX_STATIC:
        case EX_FIELD:
            return e->u.field.type;
        case EX_NEW:
            return TY_OBJECT;
        case EX_NULL:
            return TY_OBJECT;
        case EX_INSTANCEOF:
            return TY_BOOL;
        case EX_CAST:
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "long") == 0) {
                return TY_LONG;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "float") == 0) {
                return TY_FLOAT;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "double") == 0) {
                return TY_DOUBLE;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "int") == 0) {
                return TY_INT;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "byte") == 0) {
                return TY_BYTE;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "short") == 0) {
                return TY_SHORT;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "char") == 0) {
                return TY_CHAR;
            }
            if (e->u.typeop.type_name &&
                strcmp(e->u.typeop.type_name, "java/lang/String") == 0) {
                return TY_STRING;
            }
            return TY_OBJECT;
        default:
            return TY_VOID;
    }
}

static const char *field_desc(const IrProgram *program, IrType type) {
    switch (type) {
        case TY_INT: return "I";
        case TY_LONG: return "J";
        case TY_FLOAT: return "F";
        case TY_DOUBLE: return "D";
        case TY_BYTE: return "B";
        case TY_SHORT: return "S";
        case TY_BOOL: return "Z";
        case TY_CHAR: return "C";
        case TY_STRING: return "Ljava/lang/String;";
        case TY_INT_ARRAY: return "[I";
        case TY_BOOL_ARRAY: return "[Z";
        case TY_BOOL_ARRAY2: return "[[Z";
        case TY_BOOL_ARRAY3: return "[[[Z";
        case TY_LONG_ARRAY: return "[J";
        case TY_FLOAT_ARRAY: return "[F";
        case TY_DOUBLE_ARRAY: return "[D";
        case TY_BYTE_ARRAY: return "[B";
        case TY_CHAR_ARRAY: return "[C";
        case TY_SHORT_ARRAY: return "[S";
        case TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case TY_INT_ARRAY2: return "[[I";
        case TY_LONG_ARRAY2: return "[[J";
        case TY_FLOAT_ARRAY2: return "[[F";
        case TY_DOUBLE_ARRAY2: return "[[D";
        case TY_BYTE_ARRAY2: return "[[B";
        case TY_CHAR_ARRAY2: return "[[C";
        case TY_SHORT_ARRAY2: return "[[S";
        case TY_STRING_ARRAY2: return "[[Ljava/lang/String;";
        case TY_INT_ARRAY3: return "[[[I";
        case TY_LONG_ARRAY3: return "[[[J";
        case TY_FLOAT_ARRAY3: return "[[[F";
        case TY_DOUBLE_ARRAY3: return "[[[D";
        case TY_BYTE_ARRAY3: return "[[[B";
        case TY_CHAR_ARRAY3: return "[[[C";
        case TY_SHORT_ARRAY3: return "[[[S";
        case TY_STRING_ARRAY3: return "[[[Ljava/lang/String;";
        case TY_REF_ARRAY: return "[Ljava/lang/Object;";
        case TY_REF_ARRAY2: return "[[Ljava/lang/Object;";
        case TY_REF_ARRAY3: return "[[[Ljava/lang/Object;";
        case TY_OBJECT: {
            static char buf[128];
            if (!program || !program->class_name) return "Ljava/lang/Object;";
            snprintf(buf, sizeof(buf), "L%s;", program->class_name);
            return buf;
        }
        default: return "I";
    }
}

/* 数组元素在操作数栈上的槽宽（long/double 元素为 2） */
static int array_element_slots(IrType arr_ty) {
    if (arr_ty == TY_LONG_ARRAY || arr_ty == TY_DOUBLE_ARRAY) return 2;
    return 1;
}

static IrType array_expr_type(const IrExpr *arr) {
    if (!arr) return TY_VOID;
    if (arr->kind == EX_LOCAL) return arr->local_type;
    if (arr->kind == EX_STATIC || arr->kind == EX_FIELD) return arr->u.field.type;
    return TY_VOID;
}

/* 无 program 时粗算表达式结果槽宽（类别 2 = 2） */
static int rough_result_slots(const IrExpr *e) {
    if (!e) return 1;
    switch (e->kind) {
        case EX_LONG:
        case EX_DOUBLE:
            return 2;
        case EX_LOCAL:
            return ir_type_slots(e->local_type);
        case EX_STATIC:
        case EX_FIELD:
            return ir_type_slots(e->u.field.type);
        case EX_ARRAY_LOAD:
            return array_element_slots(array_expr_type(e->u.at.array));
        case EX_NEG:
            return rough_result_slots(e->u.operand);
        case EX_BIN:
            return rough_result_slots(e->u.bin.lhs);
        case EX_COND:
            return ir_type_slots(e->u.cond.type);
        case EX_INCDEC:
            return ir_type_slots(e->u.incdec.var_type);
        case EX_ASSIGN:
            return ir_type_slots(e->u.assign.type);
        case EX_SWITCH:
            return ir_type_slots(e->u.switch_expr.type);
        case EX_ARRAY_INIT:
            return 1;
        case EX_CAST:
            if (e->u.typeop.type_name &&
                (strcmp(e->u.typeop.type_name, "long") == 0 ||
                 strcmp(e->u.typeop.type_name, "double") == 0))
                return 2;
            return 1;
        case EX_CALL:
            if (e->u.call.desc) {
                const char *p = strchr(e->u.call.desc, ')');
                if (p && (p[1] == 'J' || p[1] == 'D')) return 2;
            }
            return 1;
        default:
            return 1;
    }
}

int cg_stmts_stack(const IrStmt *stmts, int count);

int cg_expr_stack(const IrExpr *e) {
    if (!e) return 0;
    switch (e->kind) {
        case EX_INT:
        case EX_FLOAT:
        case EX_STRING:
        case EX_CLASS_LIT:
        case EX_BOOL:
        case EX_NULL:
            return 1;
        case EX_LONG:
        case EX_DOUBLE:
            return 2;
        case EX_LOCAL:
            return ir_type_slots(e->local_type);
        case EX_INSTANCEOF: {
            int d = cg_expr_stack(e->u.typeop.operand);
            /* 模式绑定的 instanceof 先 dup 再检查，峰值比操作数多 1 槽。 */
            if (e->u.typeop.slot >= 0) d++;
            return d > 255 ? 255 : d;
        }
        case EX_CAST: {
            int d = cg_expr_stack(e->u.typeop.operand);
            int out = rough_result_slots(e);
            return d > out ? d : out;
        }
        case EX_NEG:
        case EX_NOT:
            return cg_expr_stack(e->u.operand);
        case EX_BITNOT: {
            int d = cg_expr_stack(e->u.operand);
            return d > 2 ? d : 2; /* 操作数结果上再压 iconst_m1 */
        }
        case EX_BIN:
        case EX_CMP: {
            const IrExpr *lhs = e->kind == EX_BIN ? e->u.bin.lhs : e->u.cmp.lhs;
            const IrExpr *rhs = e->kind == EX_BIN ? e->u.bin.rhs : e->u.cmp.rhs;
            int left = cg_expr_stack(lhs);
            int right = cg_expr_stack(rhs);
            int left_slots = rough_result_slots(lhs);
            int nested = right > 254 - left_slots ? 255 : right + left_slots;
            return left > nested ? left : nested;
        }
        case EX_LOGIC: {
            int left = cg_expr_stack(e->u.logic.lhs);
            int right = cg_expr_stack(e->u.logic.rhs);
            int seq = left + right - 1;
            if (seq < 0) seq = 0;
            if (seq > 255) seq = 255;
            return left > seq ? left : seq;
        }
        case EX_COND: {
            int cd = cg_expr_stack(e->u.cond.cond);
            int td = cg_expr_stack(e->u.cond.then_expr);
            int ed = cg_expr_stack(e->u.cond.else_expr);
            int branch = td > ed ? td : ed;
            int out = rough_result_slots(e);
            int max = cd > branch ? cd : branch;
            return max > out ? max : out;
        }
        case EX_INCDEC: {
            int base = cg_expr_stack(e->u.incdec.target);
            int slots = rough_result_slots(e);
            /* 数组前缀会保留两份 arrayref+index，并临时放旧值/增量。 */
            int need = base + slots + 4;
            if (need > 255) need = 255;
            return need > slots ? need : slots;
        }
        case EX_ARRAY_INIT: {
            int max = 1;
            for (int i = 0; i < e->u.array_init.count; i++) {
                int d = cg_expr_stack(e->u.array_init.items[i]);
                int need = d > 253 ? 255 : d + 3;
                if (need > max) max = need;
            }
            return max;
        }
        case EX_ASSIGN: {
            int tdepth = 4;
            const IrExpr *tg = e->u.assign.target;
            if (tg) {
                if (tg->kind == EX_FIELD) tdepth = cg_expr_stack(tg->u.field.object) + 4;
                else if (tg->kind == EX_ARRAY_LOAD) {
                    tdepth = cg_expr_stack(tg->u.at.array) +
                             cg_expr_stack(tg->u.at.index) + 8;
                }
            }
            int vd = cg_expr_stack(e->u.assign.value) + tdepth;
            if (tdepth > 255) tdepth = 255;
            if (vd > 255) vd = 255;
            return tdepth > vd ? tdepth : vd;
        }
        case EX_SWITCH: {
            int d = e->u.switch_expr.stmt ? cg_expr_stack(e->u.switch_expr.stmt->expr) : 0;
            if (e->u.switch_expr.stmt) {
                IrStmt *sw = e->u.switch_expr.stmt;
                for (int j = 0; j < sw->case_count; j++) {
                    int b = cg_stmts_stack(sw->cases[j].body.items,
                                           sw->cases[j].body.count);
                    if (b > d) d = b;
                }
            }
            int out = rough_result_slots(e);
            return (d > out ? d : out) + 2;
        }
        case EX_CALL: {
            int max = e->u.call.receiver ? cg_expr_stack(e->u.call.receiver) : 0;
            int used = e->u.call.receiver ? 1 : 0;
            int pack = e->u.call.varargs_pack_from;
            if (pack < 0) {
                for (int i = 0; i < e->u.call.arg_count; i++) {
                    int depth = used + cg_expr_stack(e->u.call.args[i]);
                    if (depth > 255) depth = 255;
                    if (depth > max) max = depth;
                    used += rough_result_slots(e->u.call.args[i]);
                }
            } else {
                for (int i = 0; i < pack && i < e->u.call.arg_count; i++) {
                    int depth = used + cg_expr_stack(e->u.call.args[i]);
                    if (depth > 255) depth = 255;
                    if (depth > max) max = depth;
                    used += rough_result_slots(e->u.call.args[i]);
                }
                /* iconst + newarray：峰值 used+1；随后 array 留在栈上 */
                if (used + 1 > max) max = used + 1;
                used += 1;
                for (int i = pack; i < e->u.call.arg_count; i++) {
                    /* dup + index + value：array 已在栈上 */
                    int depth = used + 2 + cg_expr_stack(e->u.call.args[i]);
                    if (depth > 255) depth = 255;
                    if (depth > max) max = depth;
                }
            }
            int ret = rough_result_slots(e);
            if (ret > max) max = ret;
            return max > 0 ? max : 1;
        }
        case EX_STATIC:
            if (e->u.field.object) {
                int od = cg_expr_stack(e->u.field.object);
                int rs = ir_type_slots(e->u.field.type);
                return od > rs ? od : rs;
            }
            return ir_type_slots(e->u.field.type);
        case EX_NEW: {
            /* new + dup 之后逐个压入实参；varargs 打包时还要临时放数组、下标和值。 */
            int depth = 2;
            int used = 2;
            int pack = e->u.new_object.varargs_pack_from;
            if (pack < 0) {
                for (int i = 0; i < e->u.new_object.arg_count; i++) {
                    int d = used + cg_expr_stack(e->u.new_object.args[i]);
                    if (d > 255) d = 255;
                    if (d > depth) depth = d;
                    used += rough_result_slots(e->u.new_object.args[i]);
                }
            } else {
                for (int i = 0; i < pack && i < e->u.new_object.arg_count; i++) {
                    int d = used + cg_expr_stack(e->u.new_object.args[i]);
                    if (d > 255) d = 255;
                    if (d > depth) depth = d;
                    used += rough_result_slots(e->u.new_object.args[i]);
                }
                if (used + 1 > depth) depth = used + 1;
                used += 1;
                for (int i = pack; i < e->u.new_object.arg_count; i++) {
                    int d = used + 2 + cg_expr_stack(e->u.new_object.args[i]);
                    if (d > 255) d = 255;
                    if (d > depth) depth = d;
                }
            }
            return depth;
        }
        case EX_FIELD: {
            int base = cg_expr_stack(e->u.field.object);
            int out = ir_type_slots(e->u.field.type);
            return base > out ? base : out;
        }
        case EX_NEW_ARRAY: {
            int d1 = cg_expr_stack(e->u.new_array.size);
            if (!e->u.new_array.size2) return d1;
            int d2 = cg_expr_stack(e->u.new_array.size2);
            int nested = d2 > 254 ? 255 : d2 + 1;
            int max = d1 > nested ? d1 : nested;
            if (!e->u.new_array.size3) return max;
            int d3 = cg_expr_stack(e->u.new_array.size3);
            int nested3 = d3 > 253 ? 255 : d3 + 2;
            return max > nested3 ? max : nested3;
        }
        case EX_ARRAY_LOAD: {
            int base = cg_expr_stack(e->u.at.array);
            int nested = base + cg_expr_stack(e->u.at.index);
            if (nested > 255) nested = 255;
            int out = nested > base ? nested : base;
            int elem = array_element_slots(array_expr_type(e->u.at.array));
            if (elem > out) out = elem;
            return out;
        }
        case EX_ARRAY_LENGTH:
            return cg_expr_stack(e->u.operand);
        case EX_CONCAT: {
            /* 参数按顺序逐个压栈，峰值是某个前缀的和 */
            int depth = 0;
            for (int i = 0; i < e->u.concat.count; i++) {
                depth += cg_expr_stack(e->u.concat.parts[i]);
                if (depth > 255) return 255;
            }
            return depth > 0 ? depth : 1;
        }
        case EX_LAMBDA: {
            /* 捕获值依次压栈后 invokedynamic 消费并压回一个引用 */
            int depth = 0;
            for (int i = 0; i < e->u.lambda.capture_count; i++) {
                depth += cg_expr_stack(e->u.lambda.captures[i]);
                if (depth > 255) return 255;
            }
            return depth > 0 ? depth : 1;
        }
        default:
            return 0;
    }
}

int cg_stmts_stack(const IrStmt *stmts, int count) {
    int max = 0;
    for (int i = 0; i < count; i++) {
        const IrStmt *s = &stmts[i];
        int depth = cg_expr_stack(s->expr);
        if (s->kind == ST_TRY && s->resources) {
            for (int r = 0; r < s->resource_count; r++) {
                int rd = cg_expr_stack(s->resources[r].init);
                if (rd > depth) depth = rd;
            }
            if (depth < 2) depth = 2; /* 资源关闭路径的 load + 分支峰值 */
        }
        if (s->kind == ST_PRINT && depth < 255) depth++;
        /* 复合赋值需要暂存目标地址/旧值并叠加右值，给一个保守上界。 */
        if (s->compound_type != TY_VOID && depth < 250) depth += 4;
        if (s->kind == ST_ARRAY_STORE) {
            int base = cg_expr_stack(s->array);
            int with_index = base + cg_expr_stack(s->index);
            int cur = with_index;
            if (s->index2) {
                /* aaload 后栈上剩行引用，再压 index2 / index3 */
                int with_i2 = 1 + cg_expr_stack(s->index2);
                if (with_i2 > cur) cur = with_i2;
                if (s->index3) {
                    int with_i3 = 1 + cg_expr_stack(s->index3);
                    if (with_i3 > cur) cur = with_i3;
                }
                cur = cur + cg_expr_stack(s->expr); /* 粗略上界 */
            } else {
                cur = with_index + cg_expr_stack(s->expr);
            }
            if (with_index > depth) depth = with_index;
            if (cur > depth) depth = cur;
        }
        if (s->kind == ST_FIELD_STORE) {
            int base = cg_expr_stack(s->object);
            int with_value = base + cg_expr_stack(s->expr);
            if (with_value > depth) depth = with_value;
        }
        if (s->kind == ST_CTOR_CALL) {
            int cur = 1;                 /* aload_0 */
            int used = 1;
            int pack = s->ctor_varargs_pack_from;
            if (pack < 0) {
                if (cur > depth) depth = cur;
                for (int i = 0; i < s->arg_count; i++) {
                    cur = used + cg_expr_stack(s->args[i]);
                    if (cur > 255) cur = 255;
                    if (cur > depth) depth = cur;
                    used += rough_result_slots(s->args[i]);
                }
            } else {
                for (int i = 0; i < pack && i < s->arg_count; i++) {
                    cur = used + cg_expr_stack(s->args[i]);
                    if (cur > 255) cur = 255;
                    if (cur > depth) depth = cur;
                    used += rough_result_slots(s->args[i]);
                }
                if (used + 1 > depth) depth = used + 1;
                used++;
                for (int i = pack; i < s->arg_count; i++) {
                    cur = used + 2 + cg_expr_stack(s->args[i]);
                    if (cur > 255) cur = 255;
                    if (cur > depth) depth = cur;
                }
            }
        }
        if (s->kind == ST_IF || s->kind == ST_WHILE || s->kind == ST_DO ||
            s->kind == ST_FOR || s->kind == ST_BLOCK || s->kind == ST_LABEL ||
            s->kind == ST_TRY) {
            int body = cg_stmts_stack(s->then_block.items, s->then_block.count);
            int alt = cg_stmts_stack(s->else_block.items, s->else_block.count);
            if (body > depth) depth = body;
            if (alt > depth) depth = alt;
            if (s->kind == ST_FOR) {
                int ib = cg_stmts_stack(s->for_init_block.items,
                                        s->for_init_block.count);
                int ub = cg_stmts_stack(s->for_update_block.items,
                                        s->for_update_block.count);
                if (ib > depth) depth = ib;
                if (ub > depth) depth = ub;
            }
            if (s->kind == ST_TRY) {
                for (int j = 0; j < s->catch_count; j++) {
                    int cb = cg_stmts_stack(s->catches[j].body.items, s->catches[j].body.count);
                    if (cb > depth) depth = cb;
                }
                if (s->has_finally) {
                    int fb = cg_stmts_stack(s->finally_block.items, s->finally_block.count);
                    if (fb > depth) depth = fb;
                    /* any-handler 入口栈上有异常引用 */
                    if (depth < 1) depth = 1;
                }
            }
        }
        if (s->kind == ST_THROW && s->expr) {
            int te = cg_expr_stack(s->expr);
            if (te > depth) depth = te;
        }
        if (s->kind == ST_SWITCH) {
            int sel = cg_expr_stack(s->expr);
            if (sel > depth) depth = sel;
            for (int j = 0; j < s->case_count; j++) {
                int b = cg_stmts_stack(s->cases[j].body.items, s->cases[j].body.count);
                if (b > depth) depth = b;
            }
        }
        if (depth > max) max = depth;
    }
    return max;
}

static int stmt_always_returns(const IrStmt *s);

static int ir_block_has_break(const IrBlock *b);

static int ir_stmt_has_break(const IrStmt *s) {
    if (!s) return 0;
    switch (s->kind) {
        case ST_BREAK:
            return 1;
        case ST_IF:
            return ir_block_has_break(&s->then_block) ||
                   ir_block_has_break(&s->else_block);
        case ST_WHILE:
        case ST_DO:
        case ST_LABEL:
        case ST_BLOCK:
            return ir_block_has_break(&s->then_block);
        case ST_FOR:
            return ir_block_has_break(&s->for_init_block) ||
                   ir_block_has_break(&s->then_block) ||
                   ir_block_has_break(&s->for_update_block);
        case ST_SWITCH:
            for (int i = 0; i < s->case_count; i++) {
                if (ir_block_has_break(&s->cases[i].body)) return 1;
            }
            return 0;
        case ST_TRY:
            if (ir_block_has_break(&s->then_block)) return 1;
            for (int i = 0; i < s->catch_count; i++) {
                if (ir_block_has_break(&s->catches[i].body)) return 1;
            }
            return s->has_finally && ir_block_has_break(&s->finally_block);
        default:
            return 0;
    }
}

static int ir_block_has_break(const IrBlock *b) {
    if (!b) return 0;
    for (int i = 0; i < b->count; i++) {
        if (ir_stmt_has_break(&b->items[i])) return 1;
    }
    return 0;
}

static int stmt_always_returns(const IrStmt *s) {
    switch (s->kind) {
        case ST_RETURN:
        case ST_THROW:
            return 1;
        case ST_TRY: {
            int try_or_catch_abrupt =
                cg_stmts_always_return(s->then_block.items, s->then_block.count);
            if (try_or_catch_abrupt) {
                for (int i = 0; i < s->catch_count; i++) {
                    if (!cg_stmts_always_return(s->catches[i].body.items,
                                                s->catches[i].body.count)) {
                        try_or_catch_abrupt = 0;
                        break;
                    }
                }
            }
            if (s->has_finally) {
                if (try_or_catch_abrupt) return 1;
                return cg_stmts_always_return(s->finally_block.items,
                                              s->finally_block.count);
            }
            return try_or_catch_abrupt;
        }
        case ST_BREAK:
        case ST_CONTINUE:
            return 1;
        case ST_IF:
            if (s->then_block.count == 0 || s->else_block.count == 0) return 0;
            return cg_stmts_always_return(s->then_block.items, s->then_block.count) &&
                   cg_stmts_always_return(s->else_block.items, s->else_block.count);
        case ST_BLOCK:
            return cg_stmts_always_return(s->then_block.items, s->then_block.count);
        case ST_LABEL:
            if (ir_block_has_break(&s->then_block)) return 0;
            return cg_stmts_always_return(s->then_block.items, s->then_block.count);
        case ST_WHILE:
            if (s->expr && s->expr->kind == EX_BOOL && s->expr->u.int_value == 1)
                return !ir_block_has_break(&s->then_block);
            return 0;
        case ST_DO:
            if (ir_block_has_break(&s->then_block)) return 0;
            if (cg_stmts_always_return(s->then_block.items, s->then_block.count))
                return 1;
            if (s->expr && s->expr->kind == EX_BOOL && s->expr->u.int_value == 1)
                return 1;
            return 0;
        case ST_FOR:
            if (ir_block_has_break(&s->then_block)) return 0;
            if (!s->for_cond ||
                (s->for_cond->kind == EX_BOOL && s->for_cond->u.int_value == 1))
                return 1;
            return 0;
        case ST_SWITCH: {
            int has_default = 0;
            for (int i = 0; i < s->case_count; i++) {
                if (s->cases[i].is_default) has_default = 1;
            }
            if (!has_default) return 0;
            for (int i = 0; i < s->case_count; i++) {
                /* 带 break 的 case 只是跳出 switch，不表示整个 switch 必然
                   从方法返回；否则后续语句（包括隐式 return）会被误判为不可达
                   而不生成，break 的跳转目标就会落在代码末尾之外。 */
                if (ir_block_has_break(&s->cases[i].body)) return 0;
                if (!cg_stmts_always_return(s->cases[i].body.items,
                                            s->cases[i].body.count)) {
                    return 0;
                }
            }
            return 1;
        }
        default:
            return 0;
    }
}

int cg_stmts_always_return(const IrStmt *stmts, int count) {
    for (int i = 0; i < count; i++) {
        if (stmt_always_returns(&stmts[i])) return 1;
    }
    return 0;
}

static void emit_load(Buffer *code, int slot, IrType type) {
    if (type == TY_LONG) {
        if (slot >= 0 && slot <= 3) {
            buf_u1(code, (uint8_t)(0x1e + slot)); /* lload_0..3 */
        } else if (slot >= 0 && slot <= 255) {
            buf_u1(code, 0x16); /* lload */
            buf_u1(code, (uint8_t)slot);
        } else {
            type_error("local slot out of range");
        }
        return;
    }
    if (type == TY_FLOAT) {
        if (slot >= 0 && slot <= 3) {
            buf_u1(code, (uint8_t)(0x22 + slot)); /* fload_0..3 */
        } else if (slot >= 0 && slot <= 255) {
            buf_u1(code, 0x17); /* fload */
            buf_u1(code, (uint8_t)slot);
        } else {
            type_error("local slot out of range");
        }
        return;
    }
    if (type == TY_DOUBLE) {
        if (slot >= 0 && slot <= 3) {
            buf_u1(code, (uint8_t)(0x26 + slot)); /* dload_0..3 */
        } else if (slot >= 0 && slot <= 255) {
            buf_u1(code, 0x18); /* dload */
            buf_u1(code, (uint8_t)slot);
        } else {
            type_error("local slot out of range");
        }
        return;
    }
    if (slot >= 0 && slot <= 3) {
        buf_u1(code, (uint8_t)((is_ref_type(type) ? 0x2a : 0x1a) + slot));
    } else if (slot >= 0 && slot <= 255) {
        buf_u1(code, is_ref_type(type) ? 0x19 : 0x15);
        buf_u1(code, (uint8_t)slot);
    } else {
        type_error("local slot out of range");
    }
}

static void emit_store(Buffer *code, int slot, IrType type) {
    if (type == TY_LONG) {
        if (slot >= 0 && slot <= 3) {
            buf_u1(code, (uint8_t)(0x3f + slot)); /* lstore_0..3 */
        } else if (slot >= 0 && slot <= 255) {
            buf_u1(code, 0x37); /* lstore */
            buf_u1(code, (uint8_t)slot);
        } else {
            type_error("local slot out of range");
        }
        return;
    }
    if (type == TY_FLOAT) {
        if (slot >= 0 && slot <= 3) {
            buf_u1(code, (uint8_t)(0x43 + slot)); /* fstore_0..3 */
        } else if (slot >= 0 && slot <= 255) {
            buf_u1(code, 0x38); /* fstore */
            buf_u1(code, (uint8_t)slot);
        } else {
            type_error("local slot out of range");
        }
        return;
    }
    if (type == TY_DOUBLE) {
        if (slot >= 0 && slot <= 3) {
            buf_u1(code, (uint8_t)(0x47 + slot)); /* dstore_0..3 */
        } else if (slot >= 0 && slot <= 255) {
            buf_u1(code, 0x39); /* dstore */
            buf_u1(code, (uint8_t)slot);
        } else {
            type_error("local slot out of range");
        }
        return;
    }
    if (slot >= 0 && slot <= 3) {
        buf_u1(code, (uint8_t)((is_ref_type(type) ? 0x4b : 0x3b) + slot));
    } else if (slot >= 0 && slot <= 255) {
        buf_u1(code, is_ref_type(type) ? 0x3a : 0x36);
        buf_u1(code, (uint8_t)slot);
    } else {
        type_error("local slot out of range");
    }
}

static int ir_is_int_stack(IrType t) {
    return t == TY_INT || t == TY_BYTE || t == TY_SHORT || t == TY_CHAR ||
           t == TY_BOOL;
}

/* 复合赋值旧值/结果类型转换。B/S/C 在操作数栈上都是 int。 */
static void emit_numeric_conversion(Buffer *code, IrType from, IrType to) {
    if (from == to || (ir_is_int_stack(from) && ir_is_int_stack(to) &&
                       to != TY_BYTE && to != TY_SHORT && to != TY_CHAR)) {
        return;
    }

    if (to == TY_BYTE || to == TY_SHORT || to == TY_CHAR) {
        if (from == TY_LONG) buf_u1(code, 0x88);       /* l2i */
        else if (from == TY_FLOAT) buf_u1(code, 0x8b); /* f2i */
        else if (from == TY_DOUBLE) buf_u1(code, 0x8e);/* d2i */
        if (to == TY_BYTE) buf_u1(code, 0x91);
        else if (to == TY_CHAR) buf_u1(code, 0x92);
        else buf_u1(code, 0x93);
        return;
    }

    if (ir_is_int_stack(from)) {
        if (to == TY_LONG) buf_u1(code, 0x85);
        else if (to == TY_FLOAT) buf_u1(code, 0x86);
        else if (to == TY_DOUBLE) buf_u1(code, 0x87);
    } else if (from == TY_LONG) {
        if (to == TY_FLOAT) buf_u1(code, 0x89);
        else if (to == TY_DOUBLE) buf_u1(code, 0x8a);
        else if (to == TY_INT) buf_u1(code, 0x88);
    } else if (from == TY_FLOAT) {
        if (to == TY_LONG) buf_u1(code, 0x8c);
        else if (to == TY_DOUBLE) buf_u1(code, 0x8d);
        else if (to == TY_INT) buf_u1(code, 0x8b);
    } else if (from == TY_DOUBLE) {
        if (to == TY_LONG) buf_u1(code, 0x8f);
        else if (to == TY_FLOAT) buf_u1(code, 0x90);
        else if (to == TY_INT) buf_u1(code, 0x8e);
    }
}

static void emit_compound_alu(Buffer *code, int ast_op, IrType type) {
    int wide = type == TY_LONG;
    int fp = type == TY_FLOAT;
    int dp = type == TY_DOUBLE;
    uint8_t base = 0;
    switch (ast_op) {
        case OP_ADD: base = wide ? 0x61 : fp ? 0x62 : dp ? 0x63 : 0x60; break;
        case OP_SUB: base = wide ? 0x65 : fp ? 0x66 : dp ? 0x67 : 0x64; break;
        case OP_MUL: base = wide ? 0x69 : fp ? 0x6a : dp ? 0x6b : 0x68; break;
        case OP_DIV: base = wide ? 0x6d : fp ? 0x6e : dp ? 0x6f : 0x6c; break;
        case OP_REM: base = wide ? 0x71 : fp ? 0x72 : dp ? 0x73 : 0x70; break;
        case OP_AND: base = wide ? 0x7f : 0x7e; break;
        case OP_OR:  base = wide ? 0x81 : 0x80; break;
        case OP_XOR: base = wide ? 0x83 : 0x82; break;
        case OP_SHL: base = wide ? 0x79 : 0x78; break;
        case OP_SHR: base = wide ? 0x7b : 0x7a; break;
        case OP_USHR:base = wide ? 0x7d : 0x7c; break;
        default: type_error("unsupported compound operator"); return;
    }
    buf_u1(code, base);
}

/* long 比较：lcmp 后用 ifge/ifle/...；映射到与 if_icmp* 同语义的 if* */
static uint8_t lcmp_branch_op(IrCmpOp op, int when_true) {
    switch (op) {
        case CMP_EQ: return when_true ? 0x99 : 0x9a; /* ifeq / ifne */
        case CMP_NE: return when_true ? 0x9a : 0x99;
        case CMP_LT: return when_true ? 0x9b : 0x9c; /* iflt / ifge */
        case CMP_GE: return when_true ? 0x9c : 0x9b;
        case CMP_GT: return when_true ? 0x9d : 0x9e; /* ifgt / ifle */
        case CMP_LE: return when_true ? 0x9e : 0x9d;
        default: return 0x99;
    }
}

static uint8_t lcmp_true_op(IrCmpOp op) {
    return lcmp_branch_op(op, 1);
}

/* NaN 时比较为假：`<`/`<=` 用 fcmpg，其余用 fcmpl（与 javac 一致） */
static uint8_t fcmp_opcode(IrCmpOp op) {
    switch (op) {
        case CMP_LT:
        case CMP_LE:
            return 0x96; /* fcmpg */
        default:
            return 0x95; /* fcmpl */
    }
}

/* NaN 时比较为假：`<`/`<=` 用 dcmpg，其余用 dcmpl（与 javac 一致） */
static uint8_t dcmp_opcode(IrCmpOp op) {
    switch (op) {
        case CMP_LT:
        case CMP_LE:
            return 0x98; /* dcmpg */
        default:
            return 0x97; /* dcmpl */
    }
}

static void emit_expr(const IrExpr *e, Buffer *code, const CgEnv *env, const IrMethod *method);
static void emit_switch(const IrStmt *s, Buffer *code,
                        const CgEnv *env, const IrMethod *method);

/* 发出方法/构造器实参；pack >= 0 时把 pack 之后的松散 varargs 实参装进数组。 */
static void emit_call_args(const IrExpr *const *args, int argc, int pack,
                           IrType elem, const char *elem_cls,
                           Buffer *code, const CgEnv *env,
                           const IrMethod *method) {
    if (pack < 0) {
        for (int i = 0; i < argc; i++) emit_expr(args[i], code, env, method);
        return;
    }
    for (int i = 0; i < pack; i++) emit_expr(args[i], code, env, method);
    int npack = argc - pack;
    if (npack >= 0 && npack <= 5) buf_u1(code, (uint8_t)(0x03 + npack));
    else if (npack >= -128 && npack <= 127) {
        buf_u1(code, 0x10);
        buf_u1(code, (uint8_t)(int8_t)npack);
    } else {
        buf_u1(code, 0x11);
        buf_u2(code, (uint16_t)(int16_t)npack);
    }
    if (env->new_array) {
        env->new_array(env->opaque, code, elem, elem_cls, 1, 1);
    }
    uint8_t astore = 0x53; /* aastore */
    if (elem == TY_INT) astore = 0x4f;
    else if (elem == TY_LONG) astore = 0x50;
    else if (elem == TY_FLOAT) astore = 0x51;
    else if (elem == TY_DOUBLE) astore = 0x52;
    else if (elem == TY_BYTE) astore = 0x54;
    else if (elem == TY_CHAR) astore = 0x55;
    else if (elem == TY_SHORT) astore = 0x56;
    for (int i = 0; i < npack; i++) {
        buf_u1(code, 0x59); /* dup */
        if (i <= 5) buf_u1(code, (uint8_t)(0x03 + i));
        else {
            buf_u1(code, 0x10);
            buf_u1(code, (uint8_t)(int8_t)i);
        }
        emit_expr(args[pack + i], code, env, method);
        buf_u1(code, astore);
    }
}

static int cg_type_wide(IrType t) {
    return t == TY_LONG || t == TY_FLOAT || t == TY_DOUBLE;
}

static void emit_incdec_delta(Buffer *code, const CgEnv *env, IrType type, int delta) {
    if (type == TY_LONG) env->push_long(env->opaque, delta, code);
    else if (type == TY_FLOAT) env->push_float(env->opaque, (float)delta, code);
    else if (type == TY_DOUBLE) env->push_double(env->opaque, (double)delta, code);
    else env->push_int(env->opaque, delta, code);
}

/* 栈顶为旧值；计算后栈顶为按变量类型截断/转换回存的新值。 */
static void emit_incdec_calc(Buffer *code, const CgEnv *env,
                             IrType var_type, IrType update_type, int delta) {
    emit_numeric_conversion(code, var_type, update_type);
    emit_incdec_delta(code, env, update_type, delta);
    emit_compound_alu(code, OP_ADD, update_type);
    emit_numeric_conversion(code, update_type, var_type);
}

static uint8_t array_load_op(IrType t) {
    switch (t) {
        case TY_LONG: return 0x2f;
        case TY_FLOAT: return 0x30;
        case TY_DOUBLE: return 0x31;
        case TY_BYTE: return 0x33;
        case TY_BOOL: return 0x33;
        case TY_CHAR: return 0x34;
        case TY_SHORT: return 0x35;
        default: return 0x2e;
    }
}

static uint8_t array_store_op(IrType t) {
    switch (t) {
        case TY_LONG: return 0x50;
        case TY_FLOAT: return 0x51;
        case TY_DOUBLE: return 0x52;
        case TY_BYTE: return 0x54;
        case TY_BOOL: return 0x54;
        case TY_CHAR: return 0x55;
        case TY_SHORT: return 0x56;
        default: return 0x4f;
    }
}

static void emit_incdec_expr(const IrExpr *e, Buffer *code,
                             const CgEnv *env, const IrMethod *method) {
    const IrExpr *target = e->u.incdec.target;
    IrType vt = e->u.incdec.var_type;
    IrType ut = e->u.incdec.update_type;
    int delta = e->u.incdec.delta;
    int prefix = e->u.incdec.prefix;
    int wide = cg_type_wide(vt);
    uint8_t dup_value = wide ? 0x5c : 0x59;

    if (target->kind == EX_LOCAL) {
        int slot = target->u.slot;
        if (!prefix) {
            emit_expr(target, code, env, method);
            buf_u1(code, dup_value);
            emit_incdec_calc(code, env, vt, ut, delta);
            emit_store(code, slot, vt);
        } else {
            emit_expr(target, code, env, method);
            emit_incdec_calc(code, env, vt, ut, delta);
            buf_u1(code, dup_value);
            emit_store(code, slot, vt);
        }
        return;
    }

    if (target->kind == EX_STATIC) {
        const char *owner = target->u.field.owner;
        const char *name = target->u.field.name;
        const char *desc = target->u.field.desc;
        if (!prefix) {
            env->getstatic_field(env->opaque, code, owner, name, desc);
            buf_u1(code, dup_value);
            emit_incdec_calc(code, env, vt, ut, delta);
            env->putstatic_field(env->opaque, code, owner, name, desc);
        } else {
            env->getstatic_field(env->opaque, code, owner, name, desc);
            emit_incdec_calc(code, env, vt, ut, delta);
            buf_u1(code, dup_value);
            env->putstatic_field(env->opaque, code, owner, name, desc);
        }
        return;
    }

    if (target->kind == EX_FIELD) {
        const IrExpr *obj = target->u.field.object;
        const char *owner = target->u.field.owner;
        const char *name = target->u.field.name;
        const char *desc = target->u.field.desc;
        if (!prefix) {
            emit_expr(obj, code, env, method);
            buf_u1(code, 0x59); /* dup objectref */
            env->getfield(env->opaque, code, owner, name, desc);
            /* O,V -> V,O,V：计算栈顶副本后，putfield 仍以 O,N 为操作数，
               最下方保留后缀表达式的旧值 V。 */
            buf_u1(code, wide ? 0x5d : 0x5a);
            emit_incdec_calc(code, env, vt, ut, delta);
            env->putfield(env->opaque, code, owner, name, desc);
        } else {
            /* 复制两份 objectref：一份给 putfield，一份在写后重新读新值，
               避免引入 dup_x1/dup2_x1 的额外栈映射分支。 */
            emit_expr(obj, code, env, method);
            buf_u1(code, 0x59);
            buf_u1(code, 0x59);
            env->getfield(env->opaque, code, owner, name, desc);
            emit_incdec_calc(code, env, vt, ut, delta);
            env->putfield(env->opaque, code, owner, name, desc);
            env->getfield(env->opaque, code, owner, name, desc);
        }
        return;
    }

    if (target->kind == EX_ARRAY_LOAD) {
        const IrExpr *array = target->u.at.array;
        const IrExpr *index = target->u.at.index;
        uint8_t load_op = array_load_op(vt);
        uint8_t store_op = array_store_op(vt);
        if (!prefix) {
            emit_expr(array, code, env, method);
            emit_expr(index, code, env, method);
            buf_u1(code, 0x5c); /* dup2：复制 arrayref + index */
            buf_u1(code, load_op);
            /* A,I,V -> V,A,I,V：计算栈顶副本后，xastore 消费 A,I,N，
               最下方保留后缀表达式的旧值 V。 */
            buf_u1(code, wide ? 0x5e : 0x5b);
            emit_incdec_calc(code, env, vt, ut, delta);
            buf_u1(code, store_op);
        } else {
            /* 两份地址分别用于 xastore 和写后 xaload。 */
            emit_expr(array, code, env, method);
            emit_expr(index, code, env, method);
            buf_u1(code, 0x5c);
            buf_u1(code, 0x5c);
            buf_u1(code, load_op);
            emit_incdec_calc(code, env, vt, ut, delta);
            buf_u1(code, store_op);
            buf_u1(code, load_op);
        }
        return;
    }

    type_error("unsupported increment target");
}

static int cg_ir_ref_type(IrType t) {
    return t == TY_STRING || t == TY_OBJECT || ir_is_array(t);
}

static uint8_t elem_load_op_for(IrType t) {
    if (t == TY_LONG) return 0x2f;
    if (t == TY_FLOAT) return 0x30;
    if (t == TY_DOUBLE) return 0x31;
    if (t == TY_BYTE) return 0x33;
    if (t == TY_CHAR) return 0x34;
    if (t == TY_SHORT) return 0x35;
    if (cg_ir_ref_type(t)) return 0x32; /* aaload */
    return 0x2e; /* iaload */
}

static uint8_t elem_store_op_for(IrType t) {
    if (t == TY_LONG) return 0x50;
    if (t == TY_FLOAT) return 0x51;
    if (t == TY_DOUBLE) return 0x52;
    if (t == TY_BYTE || t == TY_BOOL) return 0x54; /* bastore */
    if (t == TY_CHAR) return 0x55;
    if (t == TY_SHORT) return 0x56;
    if (cg_ir_ref_type(t)) return 0x53; /* aastore */
    return 0x4f; /* iastore */
}

static void emit_array_init_expr(const IrExpr *e, Buffer *code,
                                 const CgEnv *env, const IrMethod *method) {
    int rank = e->u.array_init.rank;
    int count = e->u.array_init.count;
    if (env->push_int) env->push_int(env->opaque, count, code);
    if (env->new_array) {
        env->new_array(env->opaque, code, e->u.array_init.elem_type,
                       e->u.array_init.elem_cls, 1, rank);
    }
    uint8_t store_op;
    if (rank > 1) store_op = 0x53; /* aastore：子元素是内层数组 */
    else store_op = elem_store_op_for(e->u.array_init.elem_type);
    for (int i = 0; i < count; i++) {
        buf_u1(code, 0x59); /* dup 数组引用 */
        env->push_int(env->opaque, i, code);
        emit_expr(e->u.array_init.items[i], code, env, method);
        buf_u1(code, store_op);
    }
}

static void emit_assign_expr(const IrExpr *e, Buffer *code,
                             const CgEnv *env, const IrMethod *method) {
    const IrExpr *target = e->u.assign.target;
    IrType type = e->u.assign.type;
    IrType ct = e->u.assign.compound_type;
    int compound = ct != TY_VOID;
    int op = e->u.assign.compound_op;
    int wide = (type == TY_LONG || type == TY_DOUBLE);

    if (!target) { type_error("assignment missing target"); return; }

    if (target->kind == EX_LOCAL) {
        if (compound) {
            emit_load(code, target->u.slot, type);
            emit_numeric_conversion(code, type, ct);
            emit_expr(e->u.assign.value, code, env, method);
            emit_compound_alu(code, op, ct);
            emit_numeric_conversion(code, ct, type);
        } else {
            emit_expr(e->u.assign.value, code, env, method);
        }
        buf_u1(code, wide ? 0x5c : 0x59); /* dup / dup2 留下结果值 */
        emit_store(code, target->u.slot, type);
        return;
    }

    if (target->kind == EX_STATIC) {
        const char *owner = target->u.field.owner ? target->u.field.owner
                                                  : env->program->class_name;
        const char *name = target->u.field.name;
        const char *desc = target->u.field.desc
                               ? target->u.field.desc
                               : field_desc(env->program, type);
        if (compound) {
            env->getstatic_field(env->opaque, code, owner, name, desc);
            emit_numeric_conversion(code, type, ct);
            emit_expr(e->u.assign.value, code, env, method);
            emit_compound_alu(code, op, ct);
            emit_numeric_conversion(code, ct, type);
        } else {
            emit_expr(e->u.assign.value, code, env, method);
        }
        buf_u1(code, wide ? 0x5c : 0x59);
        env->putstatic_field(env->opaque, code, owner, name, desc);
        return;
    }

    if (target->kind == EX_FIELD) {
        const IrExpr *obj = target->u.field.object;
        const char *owner = target->u.field.owner ? target->u.field.owner
                                                  : env->program->class_name;
        const char *name = target->u.field.name;
        const char *desc = target->u.field.desc
                               ? target->u.field.desc
                               : field_desc(env->program, type);
        emit_expr(obj, code, env, method);
        if (compound) {
            buf_u1(code, 0x59); /* dup objectref */
            env->getfield(env->opaque, code, owner, name, desc);
            emit_numeric_conversion(code, type, ct);
            emit_expr(e->u.assign.value, code, env, method);
            emit_compound_alu(code, op, ct);
            emit_numeric_conversion(code, ct, type);
        } else {
            emit_expr(e->u.assign.value, code, env, method);
        }
        /* [O,V] -> [V,O,V]，putfield 消费 O,V，最下方保留表达式结果。 */
        buf_u1(code, wide ? 0x5d : 0x5a); /* dup2_x1 / dup_x1 */
        env->putfield(env->opaque, code, owner, name, desc);
        return;
    }

    if (target->kind == EX_ARRAY_LOAD) {
        emit_expr(target->u.at.array, code, env, method);
        emit_expr(target->u.at.index, code, env, method);
        uint8_t load_op = elem_load_op_for(type);
        uint8_t store_op = elem_store_op_for(type);
        if (compound) {
            buf_u1(code, 0x5c); /* dup2：复制 arrayref + index */
            buf_u1(code, load_op);
            emit_numeric_conversion(code, type, ct);
            emit_expr(e->u.assign.value, code, env, method);
            emit_compound_alu(code, op, ct);
            emit_numeric_conversion(code, ct, type);
        } else {
            emit_expr(e->u.assign.value, code, env, method);
        }
        /* [A,I,V] -> [V,A,I,V]，xastore 消费 A,I,V，最下方保留结果。 */
        buf_u1(code, wide ? 0x5e : 0x5b); /* dup2_x2 / dup_x2 */
        buf_u1(code, store_op);
        return;
    }

    type_error("unsupported assignment target");
}

static size_t emit_cond(Buffer *code, uint8_t op) {
    buf_u1(code, op);
    buf_u2(code, 0);
    return code->len - 2;
}

typedef struct {
    uint16_t start;
    uint16_t end;
} CgRange;

static void cg_range_add(CgRange **arr, int *n, int *cap,
                         uint16_t start, uint16_t end) {
    if (end <= start) return;
    if (*n >= *cap) {
        int ncap = *cap ? *cap * 2 : 4;
        CgRange *tmp = realloc(*arr, (size_t)ncap * sizeof(*tmp));
        if (!tmp) {
            type_error("out of memory");
            return;
        }
        *arr = tmp;
        *cap = ncap;
    }
    (*arr)[*n].start = start;
    (*arr)[*n].end = end;
    (*n)++;
}

static void patch(Buffer *code, size_t at, size_t target);

static void cg_add_patch(size_t **arr, int *n, int *cap, Buffer *code) {
    size_t at = emit_cond(code, 0xa7);
    if (*n >= *cap) {
        int ncap = *cap ? *cap * 2 : 4;
        size_t *tmp = realloc(*arr, (size_t)ncap * sizeof(*tmp));
        if (!tmp) return;
        *arr = tmp;
        *cap = ncap;
    }
    (*arr)[(*n)++] = at;
}

static void cg_push_frame(CgFrameKind kind, const char **labels, int label_count) {
    if (cg_frame_depth >= CG_FRAME_MAX) {
        type_error("control flow nesting too deep");
        return;
    }
    CgFrame *f = &cg_frames[cg_frame_depth++];
    memset(f, 0, sizeof(*f));
    f->kind = kind;
    f->cont_target = -1;
    if (label_count > 0 && labels) {
        f->labels = calloc((size_t)label_count, sizeof(*f->labels));
        if (f->labels) {
            for (int i = 0; i < label_count; i++) f->labels[i] = labels[i];
            f->label_count = label_count;
        }
    }
}

static int cg_frame_has_label(const CgFrame *f, const char *label) {
    for (int i = 0; i < f->label_count; i++) {
        if (f->labels[i] && label && strcmp(f->labels[i], label) == 0) return 1;
    }
    return 0;
}

static int cg_frame_is_loop(const CgFrame *f) {
    return f->kind == CG_FRAME_WHILE || f->kind == CG_FRAME_DO ||
           f->kind == CG_FRAME_FOR;
}

static CgFrame *cg_find_break_frame(const char *label) {
    for (int i = cg_frame_depth - 1; i >= 0; i--) {
        CgFrame *f = &cg_frames[i];
        if (label) {
            if (cg_frame_has_label(f, label)) return f;
        } else if (f->kind != CG_FRAME_LABEL) {
            return f;
        }
    }
    return NULL;
}

static CgFrame *cg_find_continue_frame(const char *label) {
    for (int i = cg_frame_depth - 1; i >= 0; i--) {
        CgFrame *f = &cg_frames[i];
        if (!cg_frame_is_loop(f)) continue;
        if (!label || cg_frame_has_label(f, label)) return f;
    }
    return NULL;
}

static void cg_emit_resource_closes(Buffer *code, const CgEnv *env,
                                    const IrMethod *method,
                                    const IrResource *resources, int count) {
    (void)method;
    for (int i = count - 1; i >= 0; i--) {
        int slot = resources[i].slot;
        if (slot < 0) continue;
        emit_load(code, slot, TY_OBJECT);
        size_t skip = emit_cond(code, 0xc6); /* ifnull */
        emit_load(code, slot, TY_OBJECT);
        /* 声明型资源先清空槽再调用 close：close 自身抛异常时不重复关闭；
           Java 9 复用已有变量的资源（init==NULL）不能改写调用方变量。 */
        if (resources[i].init) {
            buf_u1(code, 0x01); /* aconst_null */
            emit_store(code, slot, TY_OBJECT);
        }
        if (env->invoke_interface) {
            env->invoke_interface(env->opaque, code, "java/lang/AutoCloseable",
                                  "close", "()V", 1);
        }
        patch(code, skip, code->len);
    }
}

enum { CG_XFER_RETURN = 0, CG_XFER_BREAK = 1, CG_XFER_CONTINUE = 2 };
static void cg_emit_transfer(Buffer *code, const CgEnv *env,
                             const IrMethod *method, int xkind,
                             int target_idx, const char *label, int below_nest);

static void cg_emit_break(Buffer *code, const char *label,
                          const CgEnv *env, const IrMethod *method) {
    CgFrame *f = cg_find_break_frame(label);
    if (!f) {
        type_error("break target not found");
        return;
    }
    int target_idx = (int)(f - cg_frames);
    cg_emit_transfer(code, env, method, CG_XFER_BREAK, target_idx, label,
                     0x7fffffff);
}

static void cg_emit_continue(Buffer *code, const char *label,
                             const CgEnv *env, const IrMethod *method) {
    CgFrame *f = cg_find_continue_frame(label);
    if (!f) {
        type_error("continue target not found");
        return;
    }
    int target_idx = (int)(f - cg_frames);
    cg_emit_transfer(code, env, method, CG_XFER_CONTINUE, target_idx, label,
                     0x7fffffff);
}

static void cg_resolve_continue(Buffer *code, CgFrame *f, size_t target) {
    f->cont_target = (long)target;
    for (int i = 0; i < f->cont_n; i++) {
        patch(code, f->cont_patches[i], target);
    }
    f->cont_n = 0;
}

static void cg_pop_frame(Buffer *code, size_t exit_pc) {
    if (cg_frame_depth <= 0) return;
    CgFrame *f = &cg_frames[--cg_frame_depth];
    for (int i = 0; i < f->break_n; i++) {
        patch(code, f->break_patches[i], exit_pc);
    }
    for (int i = 0; i < f->cont_n; i++) {
        patch(code, f->cont_patches[i], exit_pc);
    }
    for (int i = 0; i < f->yield_n; i++) {
        patch(code, f->yield_patches[i], exit_pc);
    }
    free(f->break_patches);
    free(f->cont_patches);
    free(f->yield_patches);
    free(f->labels);
    memset(f, 0, sizeof(*f));
}

static void patch(Buffer *code, size_t at, size_t target) {
    long offset = (long)target - (long)(at - 1);
    buf_patch_u2(code, at, (uint16_t)(int16_t)offset);
}

static void patch_s4(Buffer *code, size_t pos, int32_t rel) {
    buf_patch_u4(code, pos, (uint32_t)rel);
}

static int switch_pad_bytes(uint32_t switch_pc) {
    return (int)((4 - ((switch_pc + 1) % 4)) % 4);
}

typedef struct {
    int32_t value;
    int index;
} SwitchKey;

static int switch_key_cmp(const void *a, const void *b) {
    const SwitchKey *x = a;
    const SwitchKey *y = b;
    if (x->value < y->value) return -1;
    if (x->value > y->value) return 1;
    return 0;
}

static uint8_t cmp_true_op(IrCmpOp op) {
    switch (op) {
        case CMP_LT: return 0xa1;
        case CMP_LE: return 0xa4;
        case CMP_GT: return 0xa3;
        case CMP_GE: return 0xa2;
        case CMP_EQ: return 0x9f;
        case CMP_NE: return 0xa0;
        default: return 0x99;
    }
}

/* 把比较/逻辑表达式求成栈上的一个布尔整数 0/1 */
static void emit_bool_value(const IrExpr *e, Buffer *code,
                            const CgEnv *env, const IrMethod *method) {
    if (!e) return;
    switch (e->kind) {
        case EX_BOOL:
            buf_u1(code, e->u.int_value ? 0x04 : 0x03);
            break;
        case EX_CMP:
            if (e->u.cmp.is_ref) {
                /* 引用比较 / 判空 → 布尔 0/1 */
                const IrExpr *lhs = e->u.cmp.lhs;
                const IrExpr *rhs = e->u.cmp.rhs;
                int eq = (e->u.cmp.op == CMP_EQ);
                if (lhs && lhs->kind == EX_NULL && rhs && rhs->kind == EX_NULL) {
                    buf_u1(code, eq ? 0x04 : 0x03);
                    break;
                }
                if (lhs && lhs->kind == EX_NULL) {
                    emit_expr(rhs, code, env, method);
                    size_t true_at = emit_cond(code, eq ? 0xc6 : 0xc7); /* ifnull / ifnonnull */
                    buf_u1(code, 0x03);
                    size_t end_at = emit_cond(code, 0xa7);
                    patch(code, true_at, code->len);
                    buf_u1(code, 0x04);
                    patch(code, end_at, code->len);
                    break;
                }
                if (rhs && rhs->kind == EX_NULL) {
                    emit_expr(lhs, code, env, method);
                    size_t true_at = emit_cond(code, eq ? 0xc6 : 0xc7);
                    buf_u1(code, 0x03);
                    size_t end_at = emit_cond(code, 0xa7);
                    patch(code, true_at, code->len);
                    buf_u1(code, 0x04);
                    patch(code, end_at, code->len);
                    break;
                }
                emit_expr(lhs, code, env, method);
                emit_expr(rhs, code, env, method);
                {
                    size_t true_at = emit_cond(code, eq ? 0xa5 : 0xa6); /* if_acmpeq / ne */
                    buf_u1(code, 0x03);
                    size_t end_at = emit_cond(code, 0xa7);
                    patch(code, true_at, code->len);
                    buf_u1(code, 0x04);
                    patch(code, end_at, code->len);
                }
                break;
            }
            emit_expr(e->u.cmp.lhs, code, env, method);
            emit_expr(e->u.cmp.rhs, code, env, method);
            {
                IrType lt = cg_expr_type(e->u.cmp.lhs, env->program, method);
                uint8_t hop;
                if (lt == TY_LONG) {
                    buf_u1(code, 0x94); /* lcmp */
                    hop = lcmp_true_op(e->u.cmp.op);
                } else if (lt == TY_FLOAT) {
                    buf_u1(code, fcmp_opcode(e->u.cmp.op));
                    hop = lcmp_true_op(e->u.cmp.op);
                } else if (lt == TY_DOUBLE) {
                    buf_u1(code, dcmp_opcode(e->u.cmp.op));
                    hop = lcmp_true_op(e->u.cmp.op);
                } else {
                    hop = cmp_true_op(e->u.cmp.op);
                }
                size_t true_at = emit_cond(code, hop);
                buf_u1(code, 0x03);
                size_t end_at = emit_cond(code, 0xa7);
                patch(code, true_at, code->len);
                buf_u1(code, 0x04);
                patch(code, end_at, code->len);
            }
            break;
        case EX_NOT:
            emit_bool_value(e->u.operand, code, env, method);
            {
                size_t zero_at = emit_cond(code, 0x9a);
                buf_u1(code, 0x04);
                size_t end_at = emit_cond(code, 0xa7);
                patch(code, zero_at, code->len);
                buf_u1(code, 0x03);
                patch(code, end_at, code->len);
            }
            break;
        case EX_LOGIC: {
            int is_and = e->u.logic.op == LOGI_AND;
            emit_bool_value(e->u.logic.lhs, code, env, method);
            size_t short_at = emit_cond(code, is_and ? 0x99 : 0x9a);
            emit_bool_value(e->u.logic.rhs, code, env, method);
            size_t end_at = emit_cond(code, 0xa7);
            patch(code, short_at, code->len);
            buf_u1(code, is_and ? 0x03 : 0x04);
            patch(code, end_at, code->len);
            break;
        }
        default:
            emit_expr(e, code, env, method);
            break;
    }
}

/* 拼接参数的槽位描述符：sema 已限制为 int/long/float/double/boolean/String */
static const char *concat_arg_desc(IrType t) {
    switch (t) {
        case TY_INT: return "I";
        case TY_LONG: return "J";
        case TY_FLOAT: return "F";
        case TY_DOUBLE: return "D";
        case TY_BYTE: return "B";
        case TY_SHORT: return "S";
        case TY_BOOL: return "Z";
        case TY_CHAR: return "C";
        case TY_STRING: return "Ljava/lang/String;";
        /* 泛型擦除/引用类型操作数按 Object 参与拼接：StringConcatFactory 的
           Object 参数等价于运行时 String.valueOf（数组也按引用传，toString 语义一致）。 */
        case TY_OBJECT:
        case TY_STRING_ARRAY:
        case TY_INT_ARRAY:
        case TY_BYTE_ARRAY:
        case TY_CHAR_ARRAY:
        case TY_SHORT_ARRAY:
        case TY_LONG_ARRAY:
        case TY_FLOAT_ARRAY:
        case TY_DOUBLE_ARRAY:
        case TY_REF_ARRAY:
        case TY_INT_ARRAY2:
        case TY_BYTE_ARRAY2:
        case TY_CHAR_ARRAY2:
        case TY_SHORT_ARRAY2:
        case TY_STRING_ARRAY2:
        case TY_LONG_ARRAY2:
        case TY_FLOAT_ARRAY2:
        case TY_DOUBLE_ARRAY2:
        case TY_REF_ARRAY2:
        case TY_INT_ARRAY3:
        case TY_BYTE_ARRAY3:
        case TY_CHAR_ARRAY3:
        case TY_SHORT_ARRAY3:
        case TY_STRING_ARRAY3:
        case TY_LONG_ARRAY3:
        case TY_FLOAT_ARRAY3:
        case TY_DOUBLE_ARRAY3:
        case TY_REF_ARRAY3:
            return "Ljava/lang/Object;";
        default: return NULL;
    }
}

static void emit_expr_impl(const IrExpr *e, Buffer *code, const CgEnv *env, const IrMethod *method) {
    if (!e) return;
    switch (e->kind) {
        case EX_INT:
            env->push_int(env->opaque, e->u.int_value, code);
            break;
        case EX_LONG:
            if (env->push_long) env->push_long(env->opaque, e->u.long_value, code);
            break;
        case EX_DOUBLE:
            if (env->push_double) env->push_double(env->opaque, e->u.double_value, code);
            break;
        case EX_FLOAT:
            if (env->push_float) env->push_float(env->opaque, e->u.float_value, code);
            break;
        case EX_BOOL:
            buf_u1(code, e->u.int_value ? 0x04 : 0x03);
            break;
        case EX_STRING:
            env->push_string(env->opaque, e->u.string, code);
            break;
        case EX_CLASS_LIT:
            if (env->push_class && e->u.string) {
                env->push_class(env->opaque, e->u.string, code);
            } else {
                type_error("class literal requires push_class");
            }
            break;
        case EX_CONCAT: {
            /* javac 的做法：字符串字面量直接并进 recipe，其余成为 \u0001 参数 */
            Buffer recipe;
            char desc[512];
            size_t at = 1;               /* 已写 '(' */
            const char *consts[16];
            int nconst = 0;
            int bad = 0;
            desc[0] = '(';
            buf_init(&recipe);
            for (int i = 0; i < e->u.concat.count; i++) {
                const IrExpr *part = e->u.concat.parts[i];
                if (part->kind == EX_STRING) {
                    const char *text = part->u.string ? part->u.string : "";
                    if (strchr(text, '\1') || strchr(text, '\2')) {
                        /* 字面量本身含占位符：改放引导方法常量，避免与 \u0001 混淆 */
                        if (nconst >= 16) {
                            type_error("too many constants in one concatenation");
                            bad = 1;
                            break;
                        }
                        consts[nconst++] = text;
                        buf_u1(&recipe, 0x02);
                    } else {
                        buf_bytes(&recipe, (const uint8_t *)text, strlen(text));
                    }
                    continue;
                }
                const char *d = concat_arg_desc(cg_expr_type(part, env->program, method));
                if (!d) {
                    type_error("unsupported string concatenation operand");
                    bad = 1;
                    break;
                }
                size_t dlen = strlen(d);
                if (at + dlen + 20 >= sizeof(desc)) {
                    type_error("string concatenation too long");
                    bad = 1;
                    break;
                }
                memcpy(desc + at, d, dlen);
                at += dlen;
                buf_u1(&recipe, 0x01);
                emit_expr(part, code, env, method);
            }
            if (!bad) {
                desc[at++] = ')';
                memcpy(desc + at, "Ljava/lang/String;", 18);
                at += 18;
                desc[at] = 0;
                if (env->invoke_dynamic_concat) {
                    env->invoke_dynamic_concat(env->opaque, code, desc,
                                               recipe.data ? (const char *)recipe.data : "",
                                               (int)recipe.len, consts, nconst);
                }
            }
            buf_free(&recipe);
            break;
        }
        case EX_LAMBDA: {
            if (!e->u.lambda.iface || !e->u.lambda.sam_name ||
                !e->u.lambda.sam_desc || !e->u.lambda.impl_owner ||
                !e->u.lambda.impl_name || !e->u.lambda.impl_desc) {
                type_error("incomplete lambda expression");
                break;
            }
            for (int i = 0; i < e->u.lambda.capture_count; i++) {
                emit_expr(e->u.lambda.captures[i], code, env, method);
            }
            char desc[1024];
            size_t at = 0;
            desc[at++] = '(';
            for (int i = 0; i < e->u.lambda.capture_count; i++) {
                const char *d = e->u.lambda.cap_descs ? e->u.lambda.cap_descs[i]
                                                      : NULL;
                if (!d) {
                    type_error("missing lambda capture descriptor");
                    return;
                }
                size_t n = strlen(d);
                if (at + n + 8 >= sizeof(desc)) {
                    type_error("lambda descriptor too long");
                    return;
                }
                memcpy(desc + at, d, n);
                at += n;
            }
            desc[at++] = ')';
            desc[at++] = 'L';
            size_t n = strlen(e->u.lambda.iface);
            if (at + n + 2 >= sizeof(desc)) {
                type_error("lambda interface name too long");
                return;
            }
            memcpy(desc + at, e->u.lambda.iface, n);
            at += n;
            desc[at++] = ';';
            desc[at] = 0;
            if (env->invoke_dynamic_lambda) {
                const char *inst_desc = e->u.lambda.inst_desc
                                            ? e->u.lambda.inst_desc
                                            : e->u.lambda.sam_desc;
                env->invoke_dynamic_lambda(env->opaque, code, e->u.lambda.iface,
                                           e->u.lambda.sam_name,
                                           e->u.lambda.sam_desc, inst_desc,
                                           desc, e->u.lambda.impl_owner,
                                           e->u.lambda.impl_name,
                                           e->u.lambda.impl_desc,
                                           e->u.lambda.ref_kind,
                                           e->u.lambda.impl_owner_iface);
            }
            break;
        }
        case EX_LOCAL:
            emit_load(code, e->u.slot, cg_expr_type(e, env->program, method));
            break;
        case EX_NEG: {
            /* 类型已由 sema 核定 */
            IrType nt = cg_expr_type(e->u.operand, env->program, method);
            emit_expr(e->u.operand, code, env, method);
            if (nt == TY_LONG) buf_u1(code, 0x75);         /* lneg */
            else if (nt == TY_FLOAT) buf_u1(code, 0x76);   /* fneg */
            else if (nt == TY_DOUBLE) buf_u1(code, 0x77);  /* dneg */
            else buf_u1(code, 0x74);                       /* ineg */
            break;
        }
        case EX_BITNOT:
            /* ~x ≡ x ^ -1 */
            emit_expr(e->u.operand, code, env, method);
            if (env->push_int) env->push_int(env->opaque, -1, code);
            buf_u1(code, 0x82); /* ixor */
            break;
        case EX_NOT:
        case EX_LOGIC:
            emit_bool_value(e, code, env, method);
            break;
        case EX_COND: {
            emit_bool_value(e->u.cond.cond, code, env, method);
            size_t else_at = emit_cond(code, 0x99); /* ifeq -> else */
            emit_expr(e->u.cond.then_expr, code, env, method);
            size_t end_at = emit_cond(code, 0xa7);  /* goto end */
            patch(code, else_at, code->len);
            emit_expr(e->u.cond.else_expr, code, env, method);
            patch(code, end_at, code->len);
            break;
        }
        case EX_INCDEC:
            emit_incdec_expr(e, code, env, method);
            break;
        case EX_BIN: {
            IrType lt = cg_expr_type(e->u.bin.lhs, env->program, method);
            int is_long = (lt == TY_LONG);
            int is_float = (lt == TY_FLOAT);
            int is_double = (lt == TY_DOUBLE);
            emit_expr(e->u.bin.lhs, code, env, method);
            emit_expr(e->u.bin.rhs, code, env, method);
            if (e->u.bin.op == OP_SHL || e->u.bin.op == OP_SHR || e->u.bin.op == OP_USHR) {
                /* JVM 移位指令的移位量必须是 int；long 移位量需显式 l2i。 */
                if (cg_expr_type(e->u.bin.rhs, env->program, method) == TY_LONG)
                    buf_u1(code, 0x88); /* l2i */
            }
            switch (e->u.bin.op) {
                case OP_ADD:
                    buf_u1(code, is_long ? 0x61 : (is_float ? 0x62 : (is_double ? 0x63 : 0x60)));
                    break;
                case OP_SUB:
                    buf_u1(code, is_long ? 0x65 : (is_float ? 0x66 : (is_double ? 0x67 : 0x64)));
                    break;
                case OP_MUL:
                    buf_u1(code, is_long ? 0x69 : (is_float ? 0x6a : (is_double ? 0x6b : 0x68)));
                    break;
                case OP_DIV:
                    buf_u1(code, is_long ? 0x6d : (is_float ? 0x6e : (is_double ? 0x6f : 0x6c)));
                    break;
                case OP_REM:
                    buf_u1(code, is_long ? 0x71 : (is_float ? 0x72 : (is_double ? 0x73 : 0x70)));
                    break;
                case OP_AND: buf_u1(code, is_long ? 0x7f : 0x7e); break;
                case OP_OR: buf_u1(code, is_long ? 0x81 : 0x80); break;
                case OP_XOR: buf_u1(code, is_long ? 0x83 : 0x82); break;
                case OP_SHL: buf_u1(code, is_long ? 0x79 : 0x78); break;
                case OP_SHR: buf_u1(code, is_long ? 0x7b : 0x7a); break;
                case OP_USHR: buf_u1(code, is_long ? 0x7d : 0x7c); break;
                default: break;
            }
            break;
        }
        case EX_CMP:
            emit_bool_value(e, code, env, method);
            break;
        case EX_CALL: {
            /* 方法存在性与描述符已由 sema 核定 */
            if (e->u.call.receiver) {
                emit_expr(e->u.call.receiver, code, env, method);
            }
            emit_call_args((const IrExpr *const *)e->u.call.args,
                           e->u.call.arg_count, e->u.call.varargs_pack_from,
                           e->u.call.varargs_elem, e->u.call.varargs_elem_cls,
                           code, env, method);
            if (e->u.call.name && e->u.call.desc) {
                /* 目标类：优先用 sema 解析出的声明类，它保证常量池引用可解析 */
                const char *owner = e->u.call.decl_owner
                                        ? e->u.call.decl_owner
                                        : e->u.call.owner
                                              ? e->u.call.owner
                                              : env->program->class_name;
                /* 三条 invoke* 指令的语义差别正是 JVM 分派模型的全部：
                   virtual 走接收者实际类，special 静态绑定，static 无接收者 */
                switch (e->u.call.invoke_kind) {
                    case IR_CALL_STATIC:
                        env->invoke_static(env->opaque, code, owner, e->u.call.name,
                                           e->u.call.desc, e->u.call.owner_iface);
                        break;
                    case IR_CALL_SPECIAL:
                        if (env->invokespecial) {
                            env->invokespecial(env->opaque, code, owner,
                                               e->u.call.name, e->u.call.desc,
                                               e->u.call.owner_iface);
                        }
                        break;
                    case IR_CALL_INTERFACE:
                        if (env->invoke_interface) {
                            /* count = 参数槽数 + 1（接收者）；J 占 2 槽 */
                            int slots = 1;
                            if (e->u.call.desc) {
                                const char *p = strchr(e->u.call.desc, '(');
                                if (p) {
                                    p++;
                                    while (*p && *p != ')') {
                                        if (*p == 'J' || *p == 'D') {
                                            slots += 2;
                                            p++;
                                            continue;
                                        }
                                        while (*p == '[') p++;
                                        if (*p == 'L') {
                                            while (*p && *p != ';') p++;
                                            if (*p == ';') p++;
                                            slots += 1;
                                        } else if (*p) {
                                            p++;
                                            slots += 1;
                                        }
                                    }
                                }
                            } else {
                                slots = e->u.call.arg_count + 1;
                            }
                            env->invoke_interface(env->opaque, code, owner,
                                                  e->u.call.name, e->u.call.desc,
                                                  slots);
                        }
                        break;
                    default:
                        if (env->invoke_virtual) {
                            env->invoke_virtual(env->opaque, code, owner,
                                                e->u.call.name, e->u.call.desc);
                        }
                        break;
                }
                if (e->u.call.checked_return_cls && env->checkcast) {
                    env->checkcast(env->opaque, code,
                                   e->u.call.checked_return_cls);
                }
            }
            break;
        }
        case EX_ASSIGN:
            emit_assign_expr(e, code, env, method);
            break;
        case EX_ARRAY_INIT:
            emit_array_init_expr(e, code, env, method);
            break;
        case EX_SWITCH: {
            const IrStmt *sw = e->u.switch_expr.stmt;
            IrStmt tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.kind = ST_SWITCH;
            tmp.slot = -1;
            tmp.is_switch_expr = 1;
            tmp.compound_op = -1;
            tmp.compound_type = TY_VOID;
            if (sw) {
                tmp.expr = sw->expr;
                tmp.cases = sw->cases;
                tmp.case_count = sw->case_count;
                tmp.labels = sw->labels;
                tmp.label_count = sw->label_count;
            }
            emit_switch(&tmp, code, env, method);
            emit_load(code, e->u.switch_expr.slot, e->u.switch_expr.type);
            break;
        }
        case EX_NEW_ARRAY: {
            emit_expr(e->u.new_array.size, code, env, method);
            int alloc_dims = 1;
            if (e->u.new_array.size2) {
                emit_expr(e->u.new_array.size2, code, env, method);
                alloc_dims = 2;
            }
            if (e->u.new_array.size3) {
                emit_expr(e->u.new_array.size3, code, env, method);
                alloc_dims = 3;
            }
            int rank = e->u.new_array.dims;
            if (rank < 1) rank = 1;
            if (rank > 3) rank = 3;
            env->new_array(env->opaque, code, e->u.new_array.elem_type,
                           e->u.new_array.elem_cls, alloc_dims, rank);
            break;
        }
        case EX_ARRAY_LOAD: {
            IrType arr = cg_expr_type(e->u.at.array, env->program, method);
            emit_expr(e->u.at.array, code, env, method);
            emit_expr(e->u.at.index, code, env, method);
            uint8_t op = 0x32; /* aaload：引用数组 / 二维外层 */
            if (arr == TY_INT_ARRAY) op = 0x2e;
            else if (arr == TY_LONG_ARRAY) op = 0x2f; /* laload */
            else if (arr == TY_FLOAT_ARRAY) op = 0x30; /* faload */
            else if (arr == TY_DOUBLE_ARRAY) op = 0x31; /* daload */
            else if (arr == TY_BOOL_ARRAY) op = 0x33; /* baload */
            else if (arr == TY_BYTE_ARRAY) op = 0x33;
            else if (arr == TY_CHAR_ARRAY) op = 0x34;
            else if (arr == TY_SHORT_ARRAY) op = 0x35;
            buf_u1(code, op);
            break;
        }
        case EX_ARRAY_LENGTH: {
            emit_expr(e->u.operand, code, env, method);
            buf_u1(code, 0xbe);                                /* arraylength */
            break;
        }
        case EX_STATIC:
            if (e->u.field.object) {
                emit_expr(e->u.field.object, code, env, method);
                buf_u1(code, 0x57); /* pop：静态字段的实例限定接收者只求值副作用 */
            }
            if (env->getstatic_field && e->u.field.name) {
                env->getstatic_field(env->opaque, code,
                                     e->u.field.owner ? e->u.field.owner
                                                      : env->program->class_name,
                                     e->u.field.name,
                                     e->u.field.desc ? e->u.field.desc
                                                     : field_desc(env->program, e->u.field.type));
                if (e->u.field.checkcast_cls && env->checkcast) {
                    env->checkcast(env->opaque, code,
                                   e->u.field.checkcast_cls);
                }
            }
            break;
        case EX_NEW:
            /* new 的类是操作数，不再是「本类」：多类编译单元下必须用声明的那个类 */
            if (env->new_object && e->u.new_object.cls) {
                env->new_object(env->opaque, code, e->u.new_object.cls);
                buf_u1(code, 0x59); /* dup */
                emit_call_args((const IrExpr *const *)e->u.new_object.args,
                               e->u.new_object.arg_count,
                               e->u.new_object.varargs_pack_from,
                               e->u.new_object.varargs_elem,
                               e->u.new_object.varargs_elem_cls,
                               code, env, method);
                if (env->invokespecial) {
                    env->invokespecial(env->opaque, code, e->u.new_object.cls, "<init>",
                                       e->u.new_object.desc ? e->u.new_object.desc
                                                            : "()V",
                                       0);
                }
            }
            break;
        case EX_FIELD:
            if (e->u.field.object) emit_expr(e->u.field.object, code, env, method);
            if (env->getfield && e->u.field.name) {
                env->getfield(env->opaque, code,
                              e->u.field.owner ? e->u.field.owner
                                               : env->program->class_name,
                              e->u.field.name,
                              e->u.field.desc ? e->u.field.desc
                                              : field_desc(env->program, e->u.field.type));
                if (e->u.field.checkcast_cls && env->checkcast) {
                    env->checkcast(env->opaque, code,
                                   e->u.field.checkcast_cls);
                }
            }
            break;
        case EX_NULL:
            buf_u1(code, 0x01);
            break;
        case EX_INSTANCEOF:
            emit_expr(e->u.typeop.operand, code, env, method);
            if (env->instanceof_cls && e->u.typeop.type_name) {
                if (e->u.typeop.slot >= 0) {
                    /* 模式绑定：栈顶保留被检查值；匹配时强转后存入绑定槽，
                       表达式结果仍为 int（1/0）。 */
                    buf_u1(code, 0x59); /* dup */
                    env->instanceof_cls(env->opaque, code, e->u.typeop.type_name);
                    size_t false_at = emit_cond(code, 0x99); /* ifeq false */
                    if (env->checkcast) {
                        env->checkcast(env->opaque, code, e->u.typeop.type_name);
                    }
                    emit_store(code, e->u.typeop.slot, TY_OBJECT);
                    buf_u1(code, 0x04); /* iconst_1 */
                    size_t end_at = emit_cond(code, 0xa7); /* goto end */
                    patch(code, false_at, code->len);
                    buf_u1(code, 0x57); /* pop */
                    buf_u1(code, 0x01); /* aconst_null：确保合流点绑定槽类型稳定 */
                    emit_store(code, e->u.typeop.slot, TY_OBJECT);
                    buf_u1(code, 0x03); /* iconst_0 */
                    patch(code, end_at, code->len);
                } else {
                    env->instanceof_cls(env->opaque, code, e->u.typeop.type_name);
                }
            }
            break;
        case EX_CAST: {
            IrType ot = cg_expr_type(e->u.typeop.operand, env->program, method);
            emit_expr(e->u.typeop.operand, code, env, method);
            const char *tn = e->u.typeop.type_name;
            if (tn && strcmp(tn, "boolean") == 0) {
                /* Boolean 拆箱调用已在 sema 层合成；Z 栈值无需数值转换。 */
                break;
            }
            if (tn && strcmp(tn, "long") == 0) {
                if (ot == TY_FLOAT) buf_u1(code, 0x8c); /* f2l */
                else if (ot == TY_DOUBLE) buf_u1(code, 0x8f); /* d2l */
                else if (ot != TY_LONG) buf_u1(code, 0x85); /* i2l */
                break;
            }
            if (tn && strcmp(tn, "float") == 0) {
                if (ot == TY_LONG) buf_u1(code, 0x89); /* l2f */
                else if (ot == TY_DOUBLE) buf_u1(code, 0x90); /* d2f */
                else if (ot != TY_FLOAT) buf_u1(code, 0x86); /* i2f */
                break;
            }
            if (tn && strcmp(tn, "double") == 0) {
                if (ot == TY_LONG) buf_u1(code, 0x8a); /* l2d */
                else if (ot == TY_FLOAT) buf_u1(code, 0x8d); /* f2d */
                else if (ot != TY_DOUBLE) buf_u1(code, 0x87); /* i2d */
                break;
            }
            if (tn && (strcmp(tn, "int") == 0 || strcmp(tn, "byte") == 0 ||
                       strcmp(tn, "short") == 0 || strcmp(tn, "char") == 0)) {
                if (ot == TY_LONG) buf_u1(code, 0x88); /* l2i */
                else if (ot == TY_FLOAT) buf_u1(code, 0x8b); /* f2i */
                else if (ot == TY_DOUBLE) buf_u1(code, 0x8e); /* d2i */
                if (strcmp(tn, "byte") == 0) buf_u1(code, 0x91); /* i2b */
                else if (strcmp(tn, "char") == 0) buf_u1(code, 0x92); /* i2c */
                else if (strcmp(tn, "short") == 0) buf_u1(code, 0x93); /* i2s */
                break;
            }
            if (env->checkcast && e->u.typeop.type_name) {
                env->checkcast(env->opaque, code, e->u.typeop.type_name);
            }
            break;
        }
        default:
            break;
    }
}

static void emit_expr(const IrExpr *e, Buffer *code, const CgEnv *env, const IrMethod *method) {
    emit_expr_impl(e, code, env, method);
}

static uint8_t cmp_branch_opcode(IrCmpOp op, int when_true) {
    switch (op) {
        case CMP_LT: return when_true ? 0xa1 : 0xa2;
        case CMP_LE: return when_true ? 0xa4 : 0xa3;
        case CMP_GT: return when_true ? 0xa3 : 0xa4;
        case CMP_GE: return when_true ? 0xa2 : 0xa1;
        case CMP_EQ: return when_true ? 0x9f : 0xa0;
        case CMP_NE: return when_true ? 0xa0 : 0x9f;
        default: return 0x99;
    }
}

static size_t emit_branch(const IrExpr *cond, int when_true, Buffer *code,
                          const CgEnv *env, const IrMethod *method) {
    if (cond && cond->kind == EX_CMP) {
        if (cond->u.cmp.is_ref) {
            const IrExpr *lhs = cond->u.cmp.lhs;
            const IrExpr *rhs = cond->u.cmp.rhs;
            int eq = (cond->u.cmp.op == CMP_EQ);
            /* when_true=0 时翻转相等语义 */
            int want_eq = when_true ? eq : !eq;
            if (lhs && lhs->kind == EX_NULL && rhs && rhs->kind == EX_NULL) {
                emit_bool_value(cond, code, env, method);
                return emit_cond(code, when_true ? 0x9a : 0x99);
            }
            if (lhs && lhs->kind == EX_NULL) {
                emit_expr(rhs, code, env, method);
                return emit_cond(code, want_eq ? 0xc6 : 0xc7);
            }
            if (rhs && rhs->kind == EX_NULL) {
                emit_expr(lhs, code, env, method);
                return emit_cond(code, want_eq ? 0xc6 : 0xc7);
            }
            emit_expr(lhs, code, env, method);
            emit_expr(rhs, code, env, method);
            return emit_cond(code, want_eq ? 0xa5 : 0xa6);
        }
            emit_expr(cond->u.cmp.lhs, code, env, method);
            emit_expr(cond->u.cmp.rhs, code, env, method);
            {
                IrType lt = cg_expr_type(cond->u.cmp.lhs, env->program, method);
                if (lt == TY_LONG) {
                    buf_u1(code, 0x94); /* lcmp */
                    return emit_cond(code, lcmp_branch_op(cond->u.cmp.op, when_true));
                }
                if (lt == TY_FLOAT) {
                    buf_u1(code, fcmp_opcode(cond->u.cmp.op));
                    return emit_cond(code, lcmp_branch_op(cond->u.cmp.op, when_true));
                }
                if (lt == TY_DOUBLE) {
                    buf_u1(code, dcmp_opcode(cond->u.cmp.op));
                    return emit_cond(code, lcmp_branch_op(cond->u.cmp.op, when_true));
                }
            }
            return emit_cond(code, cmp_branch_opcode(cond->u.cmp.op, when_true));
        }
    emit_bool_value(cond, code, env, method);
    return emit_cond(code, when_true ? 0x9a : 0x99);
}

static void emit_stmts(const IrStmt *stmts, int count, Buffer *code,
                       const CgEnv *env, const IrMethod *method);

static void cg_emit_return_op(Buffer *code, const IrMethod *method) {
    if (method->return_type == TY_VOID) {
        buf_u1(code, 0xb1);
        return;
    }
    if (method->scratch_slot >= 0)
        emit_load(code, method->scratch_slot, method->return_type);
    if (is_ref_type(method->return_type)) buf_u1(code, 0xb0);
    else if (method->return_type == TY_LONG) buf_u1(code, 0xad);
    else if (method->return_type == TY_FLOAT) buf_u1(code, 0xae);
    else if (method->return_type == TY_DOUBLE) buf_u1(code, 0xaf);
    else buf_u1(code, 0xac);
}

/* 按嵌套由内到外执行离开当前语句所需的清理（TWR 关闭 / finally 或同步块退出），
   最后完成 return/break/continue。finally 先跳转到延迟桩，再把续转移交给桩。 */
static void cg_emit_transfer(Buffer *code, const CgEnv *env,
                             const IrMethod *method, int xkind,
                             int target_idx, const char *label,
                             int below_nest) {
    int best_nest = -1;
    int best_kind = 0; /* 1=TWR close 2=finally */
    int best_idx = -1;
    for (int i = 0; i < cg_cleanup_depth; i++) {
        CgCleanup *c = &cg_cleanups[i];
        if (c->nest >= below_nest) continue;
        if (xkind != CG_XFER_RETURN && !(c->frame_base > target_idx)) continue;
        if (c->nest > best_nest) {
            best_nest = c->nest;
            best_kind = 1;
            best_idx = i;
        }
    }
    for (int i = 0; i < cg_fin_depth; i++) {
        CgFinally *f = &cg_fins[i];
        if (f->inactive || f->nest >= below_nest) continue;
        if (xkind != CG_XFER_RETURN && !(f->frame_base > target_idx)) continue;
        if (f->nest > best_nest) {
            best_nest = f->nest;
            best_kind = 2;
            best_idx = i;
        }
    }
    if (best_kind == 1) {
        const IrStmt *ts = cg_cleanups[best_idx].try_stmt;
        cg_emit_resource_closes(code, env, method, ts->resources,
                                ts->resource_count);
        cg_emit_transfer(code, env, method, xkind, target_idx, label,
                         best_nest);
        return;
    }
    if (best_kind == 2) {
        CgFinally *f = &cg_fins[best_idx];
        size_t at = emit_cond(code, 0xa7);
        CgPendingExit *p = calloc(1, sizeof(*p));
        if (!p) {
            type_error("out of memory");
            return;
        }
        p->xkind = xkind;
        p->target_idx = target_idx;
        p->label = label;
        p->below_nest = best_nest;
        p->patch = at;
        p->next = f->pending;
        f->pending = p;
        return;
    }
    if (xkind == CG_XFER_RETURN) {
        cg_emit_return_op(code, method);
        return;
    }
    if (target_idx < 0 || target_idx >= cg_frame_depth) {
        type_error(xkind == CG_XFER_BREAK ? "break target not found"
                                          : "continue target not found");
        return;
    }
    CgFrame *tf = &cg_frames[target_idx];
    if (xkind == CG_XFER_BREAK) {
        cg_add_patch(&tf->break_patches, &tf->break_n, &tf->break_cap, code);
    } else if (tf->cont_target >= 0) {
        size_t at = emit_cond(code, 0xa7);
        patch(code, at, (size_t)tf->cont_target);
    } else {
        cg_add_patch(&tf->cont_patches, &tf->cont_n, &tf->cont_cap, code);
    }
}

static void emit_switch(const IrStmt *s, Buffer *code,
                        const CgEnv *env, const IrMethod *method) {
    const IrSwitchCase *cases = s->cases;
    int ncase = s->case_count;
    int nc = 0;
    int def_idx = -1;
    for (int i = 0; i < ncase; i++) {
        if (cases[i].is_default) {
            def_idx = i;
        } else {
            nc++;
        }
    }

    emit_expr(s->expr, code, env, method);

    cg_push_frame(CG_FRAME_SWITCH, (const char **)s->labels, s->label_count);

    if (nc == 0) {
        buf_u1(code, 0x57); /* pop：仅 default 或空 switch */
        size_t *case_pc = NULL;
        if (ncase > 0) {
            case_pc = malloc((size_t)ncase * sizeof(size_t));
            for (int i = 0; i < ncase; i++) {
                case_pc[i] = code->len;
                emit_stmts(cases[i].body.items, cases[i].body.count, code, env, method);
            }
        }
        size_t exit_pc = code->len;
        cg_pop_frame(code, exit_pc);
        free(case_pc);
        return;
    }

    SwitchKey *keys = malloc((size_t)nc * sizeof(SwitchKey));
    if (!keys) {
        type_error("out of memory");
        cg_pop_frame(code, code->len);
        return;
    }
    if (getenv("CSGC_DEBUG_SWITCH"))
        fprintf(stderr, "[EMIT-SWITCH] ncase=%d nc=%d def_idx=%d is_expr=%d\n",
                ncase, nc, def_idx, s->is_switch_expr);
    int ki = 0;
    int32_t lo = 0, hi = 0;
    for (int i = 0; i < ncase; i++) {
        if (cases[i].is_default) continue;
        if (ki == 0) {
            lo = hi = cases[i].value;
        } else {
            if (cases[i].value < lo) lo = cases[i].value;
            if (cases[i].value > hi) hi = cases[i].value;
        }
        keys[ki].value = cases[i].value;
        keys[ki].index = i;
        ki++;
    }

    int use_table = 0;
    if (nc >= 1) {
        int64_t span = (int64_t)hi - (int64_t)lo + 1;
        if (span > 0 && span <= (int64_t)nc * 2) use_table = 1;
    }

    size_t switch_pc = code->len;
    buf_u1(code, use_table ? (uint8_t)0xaa : (uint8_t)0xab);
    int pad = switch_pad_bytes((uint32_t)switch_pc);
    for (int p = 0; p < pad; p++) buf_u1(code, 0);

    size_t default_at = code->len;
    buf_u4(code, 0);
    size_t body_start = 0;

    if (use_table) {
        buf_u4(code, (uint32_t)lo);
        buf_u4(code, (uint32_t)hi);
        int32_t nslots = hi - lo + 1;
        size_t *slot_at = malloc((size_t)nslots * sizeof(size_t));
        if (!slot_at) {
            type_error("out of memory");
            free(keys);
            cg_pop_frame(code, code->len);
            return;
        }
        for (int32_t s = 0; s < nslots; s++) {
            slot_at[s] = code->len;
            buf_u4(code, 0);
        }
        body_start = code->len;
        size_t *entry_pc = malloc((size_t)ncase * sizeof(size_t));
        if (!entry_pc) {
            free(slot_at);
            free(keys);
            type_error("out of memory");
            cg_pop_frame(code, code->len);
            return;
        }
        for (int i = 0; i < ncase; i++) {
            entry_pc[i] = code->len;
            emit_stmts(cases[i].body.items, cases[i].body.count, code, env, method);
        }
        size_t exit_pc = code->len;
        size_t def_pc;
        size_t pop_pc = exit_pc;
        if (s->is_switch_expr && def_idx < 0) {
            /* switch 表达式无显式 default：缺省边必须抛异常，不能直接落到读结果槽，
               否则该槽在此路径上未赋值，StackMapTable 合并为 TOP 校验失败。 */
            size_t throw_pc = code->len;
            env->new_object(env->opaque, code, "java/lang/IncompatibleClassChangeError");
            buf_u1(code, 0x59); /* dup */
            env->invokespecial(env->opaque, code, "java/lang/IncompatibleClassChangeError",
                               "<init>", "()V", 0);
            buf_u1(code, 0xbf); /* athrow */
            def_pc = throw_pc;
            pop_pc = code->len;
        } else {
            def_pc = (def_idx >= 0) ? entry_pc[def_idx] : exit_pc;
        }
        patch_s4(code, default_at, (int32_t)((int64_t)def_pc - (int64_t)switch_pc));

        for (int i = 0; i < ncase; i++) {
            if (cases[i].is_default) continue;
            int32_t slot = cases[i].value - lo;
            if (slot >= 0 && slot < nslots) {
                patch_s4(code, slot_at[slot],
                         (int32_t)((int64_t)entry_pc[i] - (int64_t)switch_pc));
            }
        }
        for (int32_t s = 0; s < nslots; s++) {
            uint32_t cur = rd_u4(code->data + slot_at[s]);
            if (cur == 0) {
                patch_s4(code, slot_at[s],
                         (int32_t)((int64_t)def_pc - (int64_t)switch_pc));
            }
        }
        cg_pop_frame(code, pop_pc);
        free(slot_at);
        free(entry_pc);
        free(keys);
        return;
    }

    /* lookupswitch */
    qsort(keys, (size_t)nc, sizeof(SwitchKey), switch_key_cmp);
    size_t npairs_at = code->len;
    buf_u4(code, (uint32_t)nc);
    size_t *match_at = malloc((size_t)nc * sizeof(size_t));
    size_t *off_at = malloc((size_t)nc * sizeof(size_t));
    if (!match_at || !off_at) {
        free(match_at);
        free(off_at);
        free(keys);
        type_error("out of memory");
        cg_pop_frame(code, code->len);
        return;
    }
    for (int i = 0; i < nc; i++) {
        match_at[i] = code->len;
        buf_u4(code, (uint32_t)keys[i].value);
        off_at[i] = code->len;
        buf_u4(code, 0);
    }
    body_start = code->len;
    size_t *entry_pc = malloc((size_t)ncase * sizeof(size_t));
    if (!entry_pc) {
        free(match_at);
        free(off_at);
        free(keys);
        type_error("out of memory");
        cg_pop_frame(code, code->len);
        return;
    }
    for (int i = 0; i < ncase; i++) {
        entry_pc[i] = code->len;
        emit_stmts(cases[i].body.items, cases[i].body.count, code, env, method);
    }
    size_t exit_pc = code->len;
    size_t def_pc;
    size_t pop_pc = exit_pc;
    if (s->is_switch_expr && def_idx < 0) {
        size_t throw_pc = code->len;
        env->new_object(env->opaque, code, "java/lang/IncompatibleClassChangeError");
        buf_u1(code, 0x59); /* dup */
        env->invokespecial(env->opaque, code, "java/lang/IncompatibleClassChangeError",
                           "<init>", "()V", 0);
        buf_u1(code, 0xbf); /* athrow */
        def_pc = throw_pc;
        pop_pc = code->len;
    } else {
        def_pc = (def_idx >= 0) ? entry_pc[def_idx] : exit_pc;
    }
    patch_s4(code, default_at, (int32_t)((int64_t)def_pc - (int64_t)switch_pc));
    for (int i = 0; i < nc; i++) {
        int idx = keys[i].index;
        patch_s4(code, off_at[i], (int32_t)((int64_t)entry_pc[idx] - (int64_t)switch_pc));
    }
    cg_pop_frame(code, pop_pc);
    free(match_at);
    free(off_at);
    free(entry_pc);
    free(keys);
    (void)body_start;
    (void)npairs_at;
}

static void emit_stmt(const IrStmt *s, Buffer *code,
                      const CgEnv *env, const IrMethod *method) {
    g_line = s->line;
    g_col = s->col;
    switch (s->kind) {
        case ST_PRINT: {
            env->getstatic_out(env->opaque, code, s->print_err);
            if (!s->expr) { /* print()/println()：只有接收者，没有值 */
                env->invoke_println(env->opaque, code, TY_VOID, s->print_no_newline);
                break;
            }
            IrType type = cg_expr_type(s->expr, env->program, method);
            emit_expr(s->expr, code, env, method);
            env->invoke_println(env->opaque, code, type, s->print_no_newline);
            break;
        }
        case ST_RETURN:
            if (!s->expr) {
                if (cg_cleanup_depth > 0 || cg_fin_depth > 0) {
                    cg_emit_transfer(code, env, method, CG_XFER_RETURN, -1,
                                     NULL, 0x7fffffff);
                } else {
                    buf_u1(code, 0xb1); /* void 方法直接 return */
                }
                break;
            }
            emit_expr(s->expr, code, env, method);
            if (cg_cleanup_depth > 0 || cg_fin_depth > 0) {
                if (method->scratch_slot >= 0) {
                    emit_store(code, method->scratch_slot,
                               method->return_type);
                    cg_emit_transfer(code, env, method, CG_XFER_RETURN, -1,
                                     NULL, 0x7fffffff);
                } else {
                    buf_u1(code, 0xb1);
                }
            } else if (is_ref_type(method->return_type)) {
                buf_u1(code, 0xb0);
            } else if (method->return_type == TY_LONG) {
                buf_u1(code, 0xad); /* lreturn */
            } else if (method->return_type == TY_FLOAT) {
                buf_u1(code, 0xae); /* freturn */
            } else if (method->return_type == TY_DOUBLE) {
                buf_u1(code, 0xaf); /* dreturn */
            } else {
                buf_u1(code, 0xac); /* ireturn */
            }
            break;
        case ST_DECL:
        case ST_ASSIGN: {
            /* 赋值类型已由 sema 核定 */
            if (s->kind == ST_DECL && !s->expr) break;
            if (s->kind == ST_ASSIGN && s->compound_type != TY_VOID) {
                emit_load(code, s->slot, s->type);
                emit_numeric_conversion(code, s->type, s->compound_type);
                emit_expr(s->expr, code, env, method);
                emit_compound_alu(code, s->compound_op, s->compound_type);
                emit_numeric_conversion(code, s->compound_type, s->type);
            } else {
                emit_expr(s->expr, code, env, method);
            }
            emit_store(code, s->slot, s->type);
            break;
        }
        case ST_YIELD: {
            emit_expr(s->expr, code, env, method);
            emit_store(code, s->slot, s->type);
            CgFrame *yf = NULL;
            for (int i = cg_frame_depth - 1; i >= 0; i--) {
                if (cg_frames[i].kind == CG_FRAME_SWITCH) {
                    yf = &cg_frames[i];
                    break;
                }
            }
            if (!yf) {
                type_error("yield outside switch expression");
                break;
            }
            cg_add_patch(&yf->yield_patches, &yf->yield_n, &yf->yield_cap, code);
            break;
        }
        case ST_STATIC_STORE: {
            if (s->compound_type != TY_VOID) {
                if (env->getstatic_field && s->field_name) {
                    env->getstatic_field(env->opaque, code,
                                         s->field_owner ? s->field_owner
                                                        : env->program->class_name,
                                         s->field_name,
                                         s->field_desc ? s->field_desc
                                                       : field_desc(env->program, s->type));
                }
                emit_numeric_conversion(code, s->type, s->compound_type);
                emit_expr(s->expr, code, env, method);
                emit_compound_alu(code, s->compound_op, s->compound_type);
                emit_numeric_conversion(code, s->compound_type, s->type);
            } else {
                emit_expr(s->expr, code, env, method);
            }
            if (env->putstatic_field && s->field_name) {
                env->putstatic_field(env->opaque, code,
                                     s->field_owner ? s->field_owner
                                                    : env->program->class_name,
                                     s->field_name,
                                     s->field_desc ? s->field_desc
                                                   : field_desc(env->program, s->type));
            }
            break;
        }
        case ST_FIELD_STORE: {
            emit_expr(s->object, code, env, method);
            if (s->compound_type != TY_VOID) {
                buf_u1(code, 0x59); /* dup：保留 putfield 所需对象引用 */
                if (env->getfield && s->field_name) {
                    env->getfield(env->opaque, code,
                                  s->field_owner ? s->field_owner
                                                 : env->program->class_name,
                                  s->field_name,
                                  s->field_desc ? s->field_desc
                                                : field_desc(env->program, s->type));
                }
                emit_numeric_conversion(code, s->type, s->compound_type);
                emit_expr(s->expr, code, env, method);
                emit_compound_alu(code, s->compound_op, s->compound_type);
                emit_numeric_conversion(code, s->compound_type, s->type);
            } else {
                emit_expr(s->expr, code, env, method);
            }
            if (env->putfield && s->field_name) {
                env->putfield(env->opaque, code,
                              s->field_owner ? s->field_owner
                                             : env->program->class_name,
                              s->field_name,
                              s->field_desc ? s->field_desc
                                            : field_desc(env->program, s->type));
            }
            break;
        }
        case ST_IF: {
            size_t false_patch = emit_branch(s->expr, 0, code, env, method);
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            /* then 分支已经终止时不存在「落到 else」的路径，merge jump 是死代码，
               且它的目标会落在代码末尾之外（非法分支），因此不发。 */
            int then_dies = cg_stmts_always_return(s->then_block.items,
                                                   s->then_block.count);
            size_t goto_patch = 0;
            int has_goto = 0;
            if (s->else_block.count > 0 && !then_dies) {
                goto_patch = emit_cond(code, 0xa7);
                has_goto = 1;
            }
            patch(code, false_patch, code->len);
            if (s->else_block.count > 0) {
                emit_stmts(s->else_block.items, s->else_block.count, code, env, method);
                if (has_goto) patch(code, goto_patch, code->len);
            }
            break;
        }
        case ST_WHILE: {
            /* 字面 true 的循环没有退出路径：javac 对常量条件也不发条件判断，
               否则 ifeq 的目标会落在代码末尾之外。 */
            int forever = s->expr && s->expr->kind == EX_BOOL && s->expr->u.int_value == 1;
            size_t loop_start = code->len;
            cg_push_frame(CG_FRAME_WHILE, (const char **)s->labels, s->label_count);
            if (cg_frame_depth > 0) cg_frames[cg_frame_depth - 1].cont_target = (long)loop_start;
            size_t exit_patch = 0;
            int has_exit = 0;
            if (!forever) {
                exit_patch = emit_branch(s->expr, 0, code, env, method);
                has_exit = 1;
            }
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            /* 循环体已经终止时回边不可达，不发 */
            if (!cg_stmts_always_return(s->then_block.items, s->then_block.count)) {
                size_t back = emit_cond(code, 0xa7);
                patch(code, back, loop_start);
            }
            if (has_exit) patch(code, exit_patch, code->len);
            cg_pop_frame(code, code->len);
            break;
        }
        case ST_DO: {
            size_t loop_start = code->len;
            cg_push_frame(CG_FRAME_DO, (const char **)s->labels, s->label_count);
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            int body_dies = cg_stmts_always_return(s->then_block.items,
                                                   s->then_block.count);
            int has_cont = cg_frame_depth > 0 && cg_frames[cg_frame_depth - 1].cont_n > 0;
            if (!body_dies || has_cont) {
                if (cg_frame_depth > 0) {
                    cg_resolve_continue(code, &cg_frames[cg_frame_depth - 1], code->len);
                }
                size_t back = emit_branch(s->expr, 1, code, env, method);
                patch(code, back, loop_start);
            }
            size_t exit_pc = code->len;
            cg_pop_frame(code, exit_pc);
            break;
        }
        case ST_FOR: {
            emit_stmts(s->for_init_block.items, s->for_init_block.count,
                       code, env, method);
            size_t loop_start = code->len;
            cg_push_frame(CG_FRAME_FOR, (const char **)s->labels, s->label_count);
            int forever = !s->for_cond ||
                          (s->for_cond->kind == EX_BOOL &&
                           s->for_cond->u.int_value == 1);
            size_t exit_patch = 0;
            int has_exit = 0;
            if (!forever) {
                exit_patch = emit_branch(s->for_cond, 0, code, env, method);
                has_exit = 1;
            }
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            int body_dies = cg_stmts_always_return(s->then_block.items,
                                                   s->then_block.count);
            int has_cont = cg_frame_depth > 0 && cg_frames[cg_frame_depth - 1].cont_n > 0;
            if (!body_dies || has_cont) {
                if (cg_frame_depth > 0) {
                    cg_resolve_continue(code, &cg_frames[cg_frame_depth - 1], code->len);
                }
                emit_stmts(s->for_update_block.items, s->for_update_block.count,
                           code, env, method);
                if (!cg_stmts_always_return(s->for_update_block.items,
                                            s->for_update_block.count)) {
                    size_t back = emit_cond(code, 0xa7);
                    patch(code, back, loop_start);
                }
            }
            if (has_exit) patch(code, exit_patch, code->len);
            cg_pop_frame(code, code->len);
            break;
        }
        case ST_LABEL: {
            const char *lbl[1] = { s->label };
            cg_push_frame(CG_FRAME_LABEL, lbl, s->label ? 1 : 0);
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            size_t exit_pc = code->len;
            cg_pop_frame(code, exit_pc);
            break;
        }
        case ST_BLOCK:
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            break;
        case ST_CTOR_CALL: {
            buf_u1(code, 0x2a); /* aload_0：此刻的 this 还是「未初始化」的 */
            emit_call_args((const IrExpr *const *)s->args, s->arg_count,
                           s->ctor_varargs_pack_from, s->ctor_varargs_elem,
                           s->ctor_varargs_elem_cls, code, env, method);
            if (env->invokespecial && s->ctor_owner && s->ctor_desc) {
                /* JVMS 4.10.1.9：未初始化对象的 <init> 只能指向本类或直接父类 */
                env->invokespecial(env->opaque, code, s->ctor_owner, "<init>",
                                   s->ctor_desc, 0);
            }
            break;
        }
        case ST_ARRAY_STORE: {
            IrType arr = cg_expr_type(s->array, env->program, method);
            emit_expr(s->array, code, env, method);
            emit_expr(s->index, code, env, method);
            IrType store_arr = arr;
            if (s->index2) {
                /* a[i][j] = v / a[i][j][k] = v：先 aaload 取出子数组 */
                buf_u1(code, 0x32);
                emit_expr(s->index2, code, env, method);
                store_arr = ir_element_type(arr);
                if (s->index3) {
                    buf_u1(code, 0x32);
                    emit_expr(s->index3, code, env, method);
                    store_arr = ir_element_type(store_arr);
                }
            }
            if (s->compound_type != TY_VOID) {
                /* 地址栈为 arrayref/index（多维时是最内层数组与末维下标），
                   dup2 复制一份给 xaload，原地址留给 xastore。 */
                buf_u1(code, 0x5c); /* dup2 */
                uint8_t load_op = 0x32; /* aaload */
                if (store_arr == TY_INT_ARRAY) load_op = 0x2e;
                else if (store_arr == TY_LONG_ARRAY) load_op = 0x2f;
                else if (store_arr == TY_FLOAT_ARRAY) load_op = 0x30;
                else if (store_arr == TY_DOUBLE_ARRAY) load_op = 0x31;
                else if (store_arr == TY_BOOL_ARRAY) load_op = 0x33;
                else if (store_arr == TY_BYTE_ARRAY) load_op = 0x33;
                else if (store_arr == TY_CHAR_ARRAY) load_op = 0x34;
                else if (store_arr == TY_SHORT_ARRAY) load_op = 0x35;
                buf_u1(code, load_op);
                emit_numeric_conversion(code, s->type, s->compound_type);
                emit_expr(s->expr, code, env, method);
                emit_compound_alu(code, s->compound_op, s->compound_type);
                emit_numeric_conversion(code, s->compound_type, s->type);
            } else {
                emit_expr(s->expr, code, env, method);
            }
            uint8_t op = 0x53; /* aastore */
            if (store_arr == TY_INT_ARRAY) op = 0x4f;
            else if (store_arr == TY_LONG_ARRAY) op = 0x50; /* lastore */
            else if (store_arr == TY_FLOAT_ARRAY) op = 0x51; /* fastore */
            else if (store_arr == TY_DOUBLE_ARRAY) op = 0x52; /* dastore */
            else if (store_arr == TY_BOOL_ARRAY) op = 0x54;
            else if (store_arr == TY_BYTE_ARRAY) op = 0x54;
            else if (store_arr == TY_CHAR_ARRAY) op = 0x55;
            else if (store_arr == TY_SHORT_ARRAY) op = 0x56;
            buf_u1(code, op);
            break;
        }
        case ST_EXPR: {
            emit_expr(s->expr, code, env, method);
            IrType rt = cg_expr_type(s->expr, env->program, method);
            if (rt == TY_VOID) break;
            buf_u1(code, (rt == TY_LONG || rt == TY_DOUBLE) ? 0x58 : 0x57); /* pop2 / pop */
            break;
        }
        case ST_SWITCH:
            emit_switch(s, code, env, method);
            break;
        case ST_BREAK:
            cg_emit_break(code, s->label, env, method);
            break;
        case ST_CONTINUE:
            cg_emit_continue(code, s->label, env, method);
            break;
        case ST_THROW:
            emit_expr(s->expr, code, env, method);
            buf_u1(code, 0xbf); /* athrow */
            break;
        case ST_MONITORENTER:
            emit_expr(s->expr, code, env, method);
            buf_u1(code, 0xc2);
            break;
        case ST_MONITOREXIT:
            emit_expr(s->expr, code, env, method);
            buf_u1(code, 0xc3);
            break;
        case ST_TRY: {
            int has_res = s->resource_count > 0;
            if (has_res) {
                /* Try-with-resources 降糖：资源关闭是包裹 try 体的内层 finally，
                   必须先于用户 catch / finally 执行。
                   布局：
                     [预置 null][资源初始化][try 体]
                     -> 正常路径：关闭资源、内联 finally、goto exit
                     -> 资源异常 handler：保存异常、关闭剩余资源、athrow
                     -> 用户 catch handlers（异常表先匹配资源 handler，再匹配 catch）
                     -> finally any-handler（处理 catch 体异常与资源 handler 重抛）
                     -> exit
                   关闭例程在被调前清槽，避免 close 抛异常时重复关闭。 */
                for (int i = 0; i < s->resource_count; i++) {
                    if (!s->resources[i].init) continue; /* 复用已有变量：不改写原槽 */
                    buf_u1(code, 0x01);
                    emit_store(code, s->resources[i].slot, TY_OBJECT);
                }
                uint16_t outer_start = (uint16_t)code->len;
                uint16_t res_start = outer_start;
                for (int i = 0; i < s->resource_count; i++) {
                    if (!s->resources[i].init) continue;
                    emit_expr(s->resources[i].init, code, env, method);
                    emit_store(code, s->resources[i].slot, TY_OBJECT);
                }
                if (cg_cleanup_depth < (int)(sizeof(cg_cleanups) / sizeof(cg_cleanups[0]))) {
                    cg_cleanups[cg_cleanup_depth].try_stmt = s;
                    cg_cleanups[cg_cleanup_depth].frame_base = cg_frame_depth;
                    cg_cleanups[cg_cleanup_depth].nest = ++cg_nest_seq;
                    cg_cleanup_depth++;
                }
                emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
                uint16_t body_end = (uint16_t)code->len;
                if (cg_cleanup_depth > 0) cg_cleanup_depth--;
                int try_dies = cg_stmts_always_return(s->then_block.items, s->then_block.count);

                size_t *exit_gotos = NULL;
                int exit_goto_n = 0;
                int exit_goto_cap = 0;
                uint16_t res_range_end = body_end;

                if (!try_dies) {
                    /* 正常完成路径：关闭资源后再执行用户 finally */
                    cg_emit_resource_closes(code, env, method, s->resources,
                                            s->resource_count);
                    res_range_end = (uint16_t)code->len;
                    if (s->has_finally) {
                        emit_stmts(s->finally_block.items, s->finally_block.count,
                                   code, env, method);
                    }
                    if (exit_goto_n >= exit_goto_cap) {
                        int ncap = exit_goto_cap ? exit_goto_cap * 2 : 4;
                        size_t *tmp = realloc(exit_gotos, (size_t)ncap * sizeof(*tmp));
                        if (!tmp) {
                            type_error("out of memory");
                            free(exit_gotos);
                            break;
                        }
                        exit_gotos = tmp;
                        exit_goto_cap = ncap;
                    }
                    exit_gotos[exit_goto_n++] = emit_cond(code, 0xa7);
                }

                /* 资源异常 handler：覆盖资源初始化 + try 体（+正常关闭段） */
                uint16_t res_handler_pc = (uint16_t)code->len;
                cg_exc_push(res_start, res_range_end, res_handler_pc, 0);
                emit_store(code, s->resource_exc_slot, TY_OBJECT);
                cg_emit_resource_closes(code, env, method, s->resources,
                                        s->resource_count);
                emit_load(code, s->resource_exc_slot, TY_OBJECT);
                uint16_t rethrow_pc = (uint16_t)code->len;
                buf_u1(code, 0xbf); /* athrow */
                uint16_t rethrow_end = (uint16_t)code->len;

                uint16_t *catch_starts = s->catch_count > 0
                    ? calloc((size_t)s->catch_count, sizeof(uint16_t)) : NULL;
                uint16_t *catch_ends = s->catch_count > 0
                    ? calloc((size_t)s->catch_count, sizeof(uint16_t)) : NULL;
                if (s->catch_count > 0 && (!catch_starts || !catch_ends)) {
                    type_error("out of memory");
                    free(catch_starts);
                    free(catch_ends);
                    free(exit_gotos);
                    break;
                }
                for (int i = 0; i < s->catch_count; i++) {
                    const IrCatch *c = &s->catches[i];
                    uint16_t handler_pc = (uint16_t)code->len;
                    for (int j = 0; j < c->type_count; j++) {
                        uint16_t catch_type = 0;
                        if (env->class_cp_index && c->type_names &&
                            c->type_names[j]) {
                            catch_type = env->class_cp_index(env->opaque,
                                                             c->type_names[j]);
                        }
                        /* 资源初始化 / try 体 / 关闭阶段的异常都会先进入资源 handler，
                           关闭剩余资源后统一在 rethrow_pc 重抛，再交给用户 catch。 */
                        cg_exc_push(rethrow_pc, rethrow_end, handler_pc, catch_type);
                    }
                    catch_starts[i] = handler_pc;
                    emit_store(code, c->slot, TY_OBJECT);
                    emit_stmts(c->body.items, c->body.count, code, env, method);
                    catch_ends[i] = (uint16_t)code->len;
                    if (!cg_stmts_always_return(c->body.items, c->body.count)) {
                        if (s->has_finally) {
                            emit_stmts(s->finally_block.items, s->finally_block.count,
                                       code, env, method);
                        }
                        if (exit_goto_n >= exit_goto_cap) {
                            int ncap = exit_goto_cap ? exit_goto_cap * 2 : 4;
                            size_t *tmp = realloc(exit_gotos, (size_t)ncap * sizeof(*tmp));
                            if (!tmp) {
                                type_error("out of memory");
                                free(exit_gotos);
                                free(catch_starts);
                                free(catch_ends);
                                break;
                            }
                            exit_gotos = tmp;
                            exit_goto_cap = ncap;
                        }
                        exit_gotos[exit_goto_n++] = emit_cond(code, 0xa7);
                    }
                }
                if (s->has_finally) {
                    uint16_t any_pc = (uint16_t)code->len;
                    /* 未被 catch 命中的资源重抛异常，以及 catch 体内部异常 */
                    cg_exc_push(rethrow_pc, rethrow_end, any_pc, 0);
                    for (int i = 0; i < s->catch_count; i++) {
                        if (catch_ends && catch_ends[i] > catch_starts[i]) {
                            cg_exc_push(catch_starts[i], catch_ends[i], any_pc, 0);
                        }
                    }
                    emit_store(code, s->finally_slot, TY_OBJECT);
                    emit_stmts(s->finally_block.items, s->finally_block.count,
                               code, env, method);
                    emit_load(code, s->finally_slot, TY_OBJECT);
                    buf_u1(code, 0xbf); /* athrow */
                }
                size_t exit_pc = code->len;
                for (int g = 0; g < exit_goto_n; g++) {
                    patch(code, exit_gotos[g], exit_pc);
                }
                free(exit_gotos);
                free(catch_starts);
                free(catch_ends);
                break;
            }
            CgRange *res_ranges = NULL;
            int res_range_n = 0;
            int res_range_cap = 0;
            int fin_idx = -1;
            if (s->has_finally &&
                cg_fin_depth < (int)(sizeof(cg_fins) / sizeof(cg_fins[0]))) {
                fin_idx = cg_fin_depth++;
                cg_fins[fin_idx].try_stmt = s;
                cg_fins[fin_idx].frame_base = cg_frame_depth;
                cg_fins[fin_idx].nest = ++cg_nest_seq;
                cg_fins[fin_idx].inactive = 0;
                cg_fins[fin_idx].pending = NULL;
            }
            if (has_res) {
                /* 先把所有资源槽置 null：初始化中途抛异常时，关闭例程安全跳过未赋值槽 */
                for (int i = 0; i < s->resource_count; i++) {
                    buf_u1(code, 0x01); /* aconst_null */
                    emit_store(code, s->resources[i].slot, TY_OBJECT);
                }
            }
            uint16_t try_start = (uint16_t)code->len;
            if (has_res) {
                for (int i = 0; i < s->resource_count; i++) {
                    if (!s->resources[i].init) continue; /* 复用已有变量槽 */
                    emit_expr(s->resources[i].init, code, env, method);
                    emit_store(code, s->resources[i].slot, TY_OBJECT);
                }
                if (cg_cleanup_depth < (int)(sizeof(cg_cleanups) / sizeof(cg_cleanups[0]))) {
                    cg_cleanups[cg_cleanup_depth].try_stmt = s;
                    cg_cleanups[cg_cleanup_depth].frame_base = cg_frame_depth;
                    cg_cleanups[cg_cleanup_depth].nest = ++cg_nest_seq;
                    cg_cleanup_depth++;
                }
            }
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            uint16_t try_end = (uint16_t)code->len;
            if (has_res) cg_range_add(&res_ranges, &res_range_n, &res_range_cap,
                                      try_start, try_end);
            int try_dies = cg_stmts_always_return(s->then_block.items, s->then_block.count);
            size_t *exit_gotos = NULL;
            int exit_goto_n = 0;
            int exit_goto_cap = 0;
            uint16_t *catch_starts = NULL;
            uint16_t *catch_ends = NULL;
            if (s->catch_count > 0) {
                catch_starts = calloc((size_t)s->catch_count, sizeof(uint16_t));
                catch_ends = calloc((size_t)s->catch_count, sizeof(uint16_t));
                if (!catch_starts || !catch_ends) {
                    type_error("out of memory");
                    free(catch_starts);
                    free(catch_ends);
                    free(res_ranges);
                    if (has_res && cg_cleanup_depth > 0) cg_cleanup_depth--;
                    break;
                }
            }
            if (!try_dies) {
                if (s->has_finally) {
                    uint16_t fs = (uint16_t)code->len;
                    if (fin_idx >= 0) cg_fins[fin_idx].inactive = 1;
                    emit_stmts(s->finally_block.items, s->finally_block.count,
                               code, env, method);
                    if (fin_idx >= 0) cg_fins[fin_idx].inactive = 0;
                    uint16_t fe = (uint16_t)code->len;
                    if (has_res) cg_range_add(&res_ranges, &res_range_n,
                                              &res_range_cap, fs, fe);
                }
                if (has_res) {
                    cg_emit_resource_closes(code, env, method, s->resources,
                                            s->resource_count);
                }
                if (exit_goto_n >= exit_goto_cap) {
                    int ncap = exit_goto_cap ? exit_goto_cap * 2 : 4;
                    size_t *tmp = realloc(exit_gotos, (size_t)ncap * sizeof(*tmp));
                    if (!tmp) {
                        type_error("out of memory");
                        free(exit_gotos);
                        free(catch_starts);
                        free(catch_ends);
                        free(res_ranges);
                        if (has_res && cg_cleanup_depth > 0) cg_cleanup_depth--;
                        break;
                    }
                    exit_gotos = tmp;
                    exit_goto_cap = ncap;
                }
                exit_gotos[exit_goto_n++] = emit_cond(code, 0xa7);
            }
            for (int i = 0; i < s->catch_count; i++) {
                const IrCatch *c = &s->catches[i];
                uint16_t handler_pc = (uint16_t)code->len;
                /* multi-catch：同一 handler 对每个备选类型各登记一条异常表项 */
                for (int j = 0; j < c->type_count; j++) {
                    uint16_t catch_type = 0;
                    if (env->class_cp_index && c->type_names &&
                        c->type_names[j]) {
                        catch_type = env->class_cp_index(env->opaque,
                                                         c->type_names[j]);
                    }
                    cg_exc_push(try_start, try_end, handler_pc, catch_type);
                }
                catch_starts[i] = handler_pc;
                emit_store(code, c->slot, TY_OBJECT);
                emit_stmts(c->body.items, c->body.count, code, env, method);
                catch_ends[i] = (uint16_t)code->len;
                if (has_res) cg_range_add(&res_ranges, &res_range_n,
                                          &res_range_cap, catch_starts[i],
                                          catch_ends[i]);
                if (!cg_stmts_always_return(c->body.items, c->body.count)) {
                    if (s->has_finally) {
                        uint16_t fs = (uint16_t)code->len;
                        if (fin_idx >= 0) cg_fins[fin_idx].inactive = 1;
                        emit_stmts(s->finally_block.items, s->finally_block.count,
                                   code, env, method);
                        if (fin_idx >= 0) cg_fins[fin_idx].inactive = 0;
                        uint16_t fe = (uint16_t)code->len;
                        if (has_res) cg_range_add(&res_ranges, &res_range_n,
                                                  &res_range_cap, fs, fe);
                    }
                    if (has_res) {
                        cg_emit_resource_closes(code, env, method, s->resources,
                                                s->resource_count);
                    }
                    if (exit_goto_n >= exit_goto_cap) {
                        int ncap = exit_goto_cap ? exit_goto_cap * 2 : 4;
                        size_t *tmp = realloc(exit_gotos, (size_t)ncap * sizeof(*tmp));
                        if (!tmp) {
                            type_error("out of memory");
                            free(exit_gotos);
                            free(catch_starts);
                            free(catch_ends);
                            free(res_ranges);
                            if (has_res && cg_cleanup_depth > 0) cg_cleanup_depth--;
                            break;
                        }
                        exit_gotos = tmp;
                        exit_goto_cap = ncap;
                    }
                    exit_gotos[exit_goto_n++] = emit_cond(code, 0xa7);
                }
            }
            if (s->has_finally) {
                uint16_t any_pc = (uint16_t)code->len;
                cg_exc_push(try_start, try_end, any_pc, 0);
                for (int i = 0; i < s->catch_count; i++) {
                    if (catch_ends[i] > catch_starts[i]) {
                        cg_exc_push(catch_starts[i], catch_ends[i], any_pc, 0);
                    }
                }
                emit_store(code, s->finally_slot, TY_OBJECT);
                uint16_t fs = (uint16_t)code->len;
                if (fin_idx >= 0) cg_fins[fin_idx].inactive = 1;
                emit_stmts(s->finally_block.items, s->finally_block.count,
                           code, env, method);
                if (fin_idx >= 0) cg_fins[fin_idx].inactive = 0;
                /* finally 自身总是 return/throw 时，重新抛出原异常的指令不可达；
                   留下这段无前驱的代码会在无条件转移后形成没有 StackMap 帧的
                   基本块，被 HotSpot 校验器拒绝（JVMS 4.10.1.6）。 */
                if (!cg_stmts_always_return(s->finally_block.items,
                                            s->finally_block.count)) {
                    emit_load(code, s->finally_slot, TY_OBJECT);
                    buf_u1(code, 0xbf); /* athrow */
                }
                uint16_t fe = (uint16_t)code->len;
                if (has_res) cg_range_add(&res_ranges, &res_range_n,
                                          &res_range_cap, fs, fe);
            }
            if (fin_idx >= 0) {
                CgPendingExit *pending = NULL;
                if (cg_fin_depth > fin_idx) {
                    cg_fin_depth = fin_idx;
                    pending = cg_fins[fin_idx].pending;
                    cg_fins[fin_idx].pending = NULL;
                }
                for (CgPendingExit *px = pending; px;) {
                    CgPendingExit *nx = px->next;
                    patch(code, px->patch, code->len);
                    emit_stmts(s->finally_block.items, s->finally_block.count,
                               code, env, method);
                    if (!cg_stmts_always_return(s->finally_block.items,
                                                s->finally_block.count)) {
                        cg_emit_transfer(code, env, method, px->xkind,
                                         px->target_idx, px->label,
                                         px->below_nest);
                    }
                    free(px);
                    px = nx;
                }
            }
            if (has_res) {
                uint16_t handler_pc = (uint16_t)code->len;
                for (int i = 0; i < res_range_n; i++) {
                    cg_exc_push(res_ranges[i].start, res_ranges[i].end,
                                handler_pc, 0);
                }
                emit_store(code, s->resource_exc_slot, TY_OBJECT);
                cg_emit_resource_closes(code, env, method, s->resources,
                                        s->resource_count);
                emit_load(code, s->resource_exc_slot, TY_OBJECT);
                buf_u1(code, 0xbf); /* athrow */
                if (cg_cleanup_depth > 0) cg_cleanup_depth--;
            }
            size_t exit_pc = code->len;
            for (int g = 0; g < exit_goto_n; g++) patch(code, exit_gotos[g], exit_pc);
            free(exit_gotos);
            free(catch_starts);
            free(catch_ends);
            free(res_ranges);
            break;
        }
        default:
            break;
    }
}

static void emit_stmts(const IrStmt *stmts, int count, Buffer *code,
                       const CgEnv *env, const IrMethod *method) {
    for (int i = 0; i < count; i++) {
        emit_stmt(&stmts[i], code, env, method);
        /* 终止语句之后的语句不可达，不生成（对应 javac Gen 的 alive 标记）：
           既避免死代码，也避免它们引出的分支目标落在代码末尾之外。 */
        if (stmt_always_returns(&stmts[i])) break;
    }
}

static void emit_pattern_inits(const IrMethod *method, Buffer *code) {
    for (int i = 0; i < method->pattern_slot_count; i++) {
        buf_u1(code, 0x01); /* aconst_null */
        emit_store(code, method->pattern_slots[i], TY_OBJECT);
    }
}

void cg_emit_stmts(const IrMethod *method, Buffer *code, const CgEnv *env) {
    if (!method) return;
    cg_frame_depth = 0;
    cg_cleanup_depth = 0;
    cg_fin_depth = 0;
    cg_nest_seq = 0;
    /* 构造器链（super()/this(...)）已经是 IR 里的第一条语句，这里不再插 prologue；
       这正是 javac 的做法：<init> 的字节码由 Lower 完整给出。 */
    if (method->name && strcmp(method->name, "<init>") == 0 &&
        method->stmt_count > 0 && method->stmts[0].kind == ST_CTOR_CALL) {
        emit_stmt(&method->stmts[0], code, env, method);
        emit_pattern_inits(method, code);
        if (!stmt_always_returns(&method->stmts[0])) {
            for (int i = 1; i < method->stmt_count; i++) {
                emit_stmt(&method->stmts[i], code, env, method);
                if (stmt_always_returns(&method->stmts[i])) break;
            }
        }
        return;
    }
    emit_pattern_inits(method, code);
    emit_stmts(method->stmts, method->stmt_count, code, env, method);
}
