#include "codegen.h"
#include <stdio.h>
#include <string.h>

static int g_error;
static const char *g_src = "<input>";
static int g_line = 0;
static int g_col = 0;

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
    return type == TY_STRING || ir_is_array(type);
}

static int is_int_type(IrType type) {
    return type == TY_INT || type == TY_BOOL;
}

IrType cg_expr_type(const IrExpr *e, const IrProgram *program, const IrMethod *method) {
    if (!e) return TY_VOID;
    switch (e->kind) {
        case EX_INT:
        case EX_BIN:
        case EX_NEG:
            return TY_INT;
        case EX_BOOL:
        case EX_NOT:
        case EX_LOGIC:
        case EX_CMP:
            return TY_BOOL;
        case EX_STRING:
            return TY_STRING;
        case EX_LOCAL:
            return e->local_type;   /* 解析期已确定 */
        case EX_NEW_ARRAY:
            return e->u.new_array.elem_type == TY_INT ? TY_INT_ARRAY : TY_STRING_ARRAY;
        case EX_ARRAY_LOAD:
            /* 非数组时返回 TY_VOID，由生成阶段报错 */
            return ir_element_type(cg_expr_type(e->u.at.array, program, method));
        case EX_ARRAY_LENGTH:
            return TY_INT;
        case EX_CALL: {
            const IrMethod *callee = cg_find_method(program, e->u.call.name);
            return callee ? callee->return_type : TY_INT;
        }
        default:
            return TY_VOID;
    }
}

int cg_expr_stack(const IrExpr *e) {
    if (!e) return 0;
    switch (e->kind) {
        case EX_INT:
        case EX_STRING:
        case EX_LOCAL:
        case EX_BOOL:
            return 1;
        case EX_NEG:
        case EX_NOT:
            return cg_expr_stack(e->u.operand);
        case EX_BIN:
        case EX_CMP: {
            const IrExpr *lhs = e->kind == EX_BIN ? e->u.bin.lhs : e->u.cmp.lhs;
            const IrExpr *rhs = e->kind == EX_BIN ? e->u.bin.rhs : e->u.cmp.rhs;
            int left = cg_expr_stack(lhs);
            int right = cg_expr_stack(rhs);
            int nested = right > 254 ? 255 : right + 1;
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
        case EX_CALL: {
            int max = 0;
            for (int i = 0; i < e->u.call.arg_count; i++) {
                int depth = cg_expr_stack(e->u.call.args[i]) + i;
                if (depth > 255) depth = 255;
                if (depth > max) max = depth;
            }
            return max > 0 ? max : 1;
        }
        case EX_NEW_ARRAY:
            return cg_expr_stack(e->u.new_array.size);
        case EX_ARRAY_LOAD: {
            int base = cg_expr_stack(e->u.at.array);
            int nested = base + cg_expr_stack(e->u.at.index);
            if (nested > 255) nested = 255;
            return base > nested ? base : nested;
        }
        case EX_ARRAY_LENGTH:
            return cg_expr_stack(e->u.operand);
        default:
            return 0;
    }
}

int cg_stmts_stack(const IrStmt *stmts, int count) {
    int max = 0;
    for (int i = 0; i < count; i++) {
        const IrStmt *s = &stmts[i];
        int depth = cg_expr_stack(s->expr);
        if (s->kind == ST_PRINT && depth < 255) depth++;
        if (s->kind == ST_ARRAY_STORE) {
            int base = cg_expr_stack(s->array);
            int with_index = base + cg_expr_stack(s->index);
            int with_value = with_index + cg_expr_stack(s->expr);
            if (with_index > depth) depth = with_index;
            if (with_value > depth) depth = with_value;
        }
        if (s->kind == ST_IF || s->kind == ST_WHILE || s->kind == ST_BLOCK) {
            int body = cg_stmts_stack(s->then_block.items, s->then_block.count);
            int alt = cg_stmts_stack(s->else_block.items, s->else_block.count);
            if (body > depth) depth = body;
            if (alt > depth) depth = alt;
        }
        if (depth > max) max = depth;
    }
    return max;
}

static int stmt_always_returns(const IrStmt *s) {
    switch (s->kind) {
        case ST_RETURN:
            return 1;
        case ST_IF:
            if (s->then_block.count == 0 || s->else_block.count == 0) return 0;
            return cg_stmts_always_return(s->then_block.items, s->then_block.count) &&
                   cg_stmts_always_return(s->else_block.items, s->else_block.count);
        case ST_BLOCK:
            return cg_stmts_always_return(s->then_block.items, s->then_block.count);
        case ST_WHILE:
            /* 语言目前没有 break/continue，字面 true 的循环不会走到块末尾。
               等实现 break 后，这里必须重新判定。 */
            if (s->expr && s->expr->kind == EX_BOOL && s->expr->u.int_value == 1) return 1;
            return 0;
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
    if (slot >= 0 && slot <= 3) {
        buf_u1(code, (uint8_t)((is_ref_type(type) ? 0x4b : 0x3b) + slot));
    } else if (slot >= 0 && slot <= 255) {
        buf_u1(code, is_ref_type(type) ? 0x3a : 0x36);
        buf_u1(code, (uint8_t)slot);
    } else {
        type_error("local slot out of range");
    }
}

static void emit_expr(const IrExpr *e, Buffer *code, const CgEnv *env, const IrMethod *method);

static size_t emit_cond(Buffer *code, uint8_t op) {
    buf_u1(code, op);
    buf_u2(code, 0);
    return code->len - 2;
}

static void patch(Buffer *code, size_t at, size_t target) {
    long offset = (long)target - (long)(at - 1);
    buf_patch_u2(code, at, (uint16_t)(int16_t)offset);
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
            emit_expr(e->u.cmp.lhs, code, env, method);
            emit_expr(e->u.cmp.rhs, code, env, method);
            {
                size_t true_at = emit_cond(code, cmp_true_op(e->u.cmp.op));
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

static void emit_expr_impl(const IrExpr *e, Buffer *code, const CgEnv *env, const IrMethod *method) {
    if (!e) return;
    switch (e->kind) {
        case EX_INT:
            env->push_int(env->opaque, e->u.int_value, code);
            break;
        case EX_BOOL:
            buf_u1(code, e->u.int_value ? 0x04 : 0x03);
            break;
        case EX_STRING:
            env->push_string(env->opaque, e->u.string, code);
            break;
        case EX_LOCAL:
            emit_load(code, e->u.slot, cg_expr_type(e, env->program, method));
            break;
        case EX_NEG:
            if (cg_expr_type(e->u.operand, env->program, method) != TY_INT) {
                type_error("unary minus requires int");
                break;
            }
            emit_expr(e->u.operand, code, env, method);
            buf_u1(code, 0x74);
            break;
        case EX_NOT:
        case EX_LOGIC:
            emit_bool_value(e, code, env, method);
            break;
        case EX_BIN:
            if (cg_expr_type(e->u.bin.lhs, env->program, method) != TY_INT ||
                cg_expr_type(e->u.bin.rhs, env->program, method) != TY_INT) {
                type_error("arithmetic requires int operands");
                break;
            }
            emit_expr(e->u.bin.lhs, code, env, method);
            emit_expr(e->u.bin.rhs, code, env, method);
            switch (e->u.bin.op) {
                case OP_ADD: buf_u1(code, 0x60); break;
                case OP_SUB: buf_u1(code, 0x64); break;
                case OP_MUL: buf_u1(code, 0x68); break;
                case OP_DIV: buf_u1(code, 0x6c); break;
                case OP_REM: buf_u1(code, 0x70); break;
                default: break;
            }
            break;
        case EX_CMP:
            if (!is_int_type(cg_expr_type(e->u.cmp.lhs, env->program, method)) ||
                !is_int_type(cg_expr_type(e->u.cmp.rhs, env->program, method))) {
                type_error("comparison requires numeric operands");
                break;
            }
            emit_bool_value(e, code, env, method);
            break;
        case EX_CALL: {
            const IrMethod *callee = cg_find_method(env->program, e->u.call.name);
            if (!callee) {
                type_error("unknown method call");
                break;
            }
            for (int i = 0; i < e->u.call.arg_count; i++) {
                emit_expr(e->u.call.args[i], code, env, method);
            }
            env->invoke_static(env->opaque, code, callee);
            break;
        }
        case EX_NEW_ARRAY: {
            if (cg_expr_type(e->u.new_array.size, env->program, method) != TY_INT) {
                type_error("array size must be int");
                break;
            }
            emit_expr(e->u.new_array.size, code, env, method);
            env->new_array(env->opaque, code, e->u.new_array.elem_type);
            break;
        }
        case EX_ARRAY_LOAD: {
            IrType arr = cg_expr_type(e->u.at.array, env->program, method);
            if (!ir_is_array(arr)) {
                type_error("subscripted value is not an array");
                break;
            }
            if (cg_expr_type(e->u.at.index, env->program, method) != TY_INT) {
                type_error("array index must be int");
                break;
            }
            emit_expr(e->u.at.array, code, env, method);
            emit_expr(e->u.at.index, code, env, method);
            buf_u1(code, arr == TY_INT_ARRAY ? 0x2e : 0x32);   /* iaload / aaload */
            break;
        }
        case EX_ARRAY_LENGTH: {
            if (!ir_is_array(cg_expr_type(e->u.operand, env->program, method))) {
                type_error(".length requires an array");
                break;
            }
            emit_expr(e->u.operand, code, env, method);
            buf_u1(code, 0xbe);                                /* arraylength */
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
        emit_expr(cond->u.cmp.lhs, code, env, method);
        emit_expr(cond->u.cmp.rhs, code, env, method);
        return emit_cond(code, cmp_branch_opcode(cond->u.cmp.op, when_true));
    }
    emit_bool_value(cond, code, env, method);
    return emit_cond(code, when_true ? 0x9a : 0x99);
}

static void emit_stmts(const IrStmt *stmts, int count, Buffer *code,
                       const CgEnv *env, const IrMethod *method);

static void emit_stmt(const IrStmt *s, Buffer *code,
                      const CgEnv *env, const IrMethod *method) {
    g_line = s->line;
    g_col = s->col;
    switch (s->kind) {
        case ST_PRINT: {
            IrType type = cg_expr_type(s->expr, env->program, method);
            if (type != TY_INT && type != TY_BOOL && type != TY_STRING) {
                type_error("println requires int, boolean or String");
                break;
            }
            env->getstatic_out(env->opaque, code);
            emit_expr(s->expr, code, env, method);
            env->invoke_println(env->opaque, code, type);
            break;
        }
        case ST_RETURN:
            emit_expr(s->expr, code, env, method);
            buf_u1(code, 0xac);
            break;
        case ST_DECL:
        case ST_ASSIGN: {
            IrType want = s->type;
            IrType got = cg_expr_type(s->expr, env->program, method);
            if (want == got || (is_int_type(want) && is_int_type(got))) {
                emit_expr(s->expr, code, env, method);
                emit_store(code, s->slot, want);
            } else {
                type_error("assignment type mismatch");
            }
            break;
        }
        case ST_IF: {
            size_t false_patch = emit_branch(s->expr, 0, code, env, method);
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            size_t goto_patch = 0;
            if (s->else_block.count > 0) goto_patch = emit_cond(code, 0xa7);
            patch(code, false_patch, code->len);
            if (s->else_block.count > 0) {
                emit_stmts(s->else_block.items, s->else_block.count, code, env, method);
                patch(code, goto_patch, code->len);
            }
            break;
        }
        case ST_WHILE: {
            size_t loop_start = code->len;
            size_t exit_patch = emit_branch(s->expr, 0, code, env, method);
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            size_t back = emit_cond(code, 0xa7);
            patch(code, back, loop_start);
            patch(code, exit_patch, code->len);
            break;
        }
        case ST_BLOCK:
            emit_stmts(s->then_block.items, s->then_block.count, code, env, method);
            break;
        case ST_ARRAY_STORE: {
            IrType arr = cg_expr_type(s->array, env->program, method);
            if (!ir_is_array(arr)) {
                type_error("subscripted value is not an array");
                break;
            }
            if (cg_expr_type(s->index, env->program, method) != TY_INT) {
                type_error("array index must be int");
                break;
            }
            if (cg_expr_type(s->expr, env->program, method) != s->type) {
                type_error("array element type mismatch");
                break;
            }
            emit_expr(s->array, code, env, method);
            emit_expr(s->index, code, env, method);
            emit_expr(s->expr, code, env, method);
            buf_u1(code, arr == TY_INT_ARRAY ? 0x4f : 0x53);    /* iastore / aastore */
            break;
        }
        case ST_EXPR: {
            emit_expr(s->expr, code, env, method);
            if (cg_expr_type(s->expr, env->program, method) != TY_VOID) buf_u1(code, 0x57);
            break;
        }
        default:
            break;
    }
}

static void emit_stmts(const IrStmt *stmts, int count, Buffer *code,
                       const CgEnv *env, const IrMethod *method) {
    for (int i = 0; i < count; i++) emit_stmt(&stmts[i], code, env, method);
}

void cg_emit_stmts(const IrMethod *method, Buffer *code, const CgEnv *env) {
    if (!method) return;
    emit_stmts(method->stmts, method->stmt_count, code, env, method);
}
