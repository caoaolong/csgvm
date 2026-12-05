#include "codegen.h"
#include <stdio.h>

int cg_expr_stack(const IrExpr *e) {
    if (!e) return 0;
    switch (e->kind) {
        case EX_INT:
        case EX_LOCAL:
            return 1;
        case EX_NEG:
            return cg_expr_stack(e->u.operand);
        case EX_BIN: {
            int left = cg_expr_stack(e->u.bin.lhs);
            int right = cg_expr_stack(e->u.bin.rhs);
            int nested = right > 254 ? 255 : right + 1;
            return left > nested ? left : nested;
        }
        default:
            return 0;
    }
}

static void emit_load(Buffer *code, int slot) {
    if (slot >= 0 && slot <= 3) {
        buf_u1(code, (uint8_t)(0x1a + slot));
    } else if (slot >= 0 && slot <= 255) {
        buf_u1(code, 0x15);
        buf_u1(code, (uint8_t)slot);
    } else {
        fprintf(stderr, "csgc: local slot out of range: %d\n", slot);
    }
}

void cg_emit_expr(const IrExpr *e, Buffer *code, CgPushInt push_int, void *ctx) {
    if (!e) return;
    switch (e->kind) {
        case EX_INT:
            push_int(ctx, e->u.int_value, code);
            break;
        case EX_LOCAL:
            emit_load(code, e->u.slot);
            break;
        case EX_NEG:
            cg_emit_expr(e->u.operand, code, push_int, ctx);
            buf_u1(code, 0x74);
            break;
        case EX_BIN:
            cg_emit_expr(e->u.bin.lhs, code, push_int, ctx);
            cg_emit_expr(e->u.bin.rhs, code, push_int, ctx);
            switch (e->u.bin.op) {
                case OP_ADD: buf_u1(code, 0x60); break;
                case OP_SUB: buf_u1(code, 0x64); break;
                case OP_MUL: buf_u1(code, 0x68); break;
                case OP_DIV: buf_u1(code, 0x6c); break;
                case OP_REM: buf_u1(code, 0x70); break;
                default: break;
            }
            break;
        default:
            break;
    }
}
