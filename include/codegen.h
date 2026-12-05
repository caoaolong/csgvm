#ifndef CODEGEN_H
#define CODEGEN_H

#include "csg.h"
#include "ir.h"

typedef void (*CgPushInt)(void *ctx, int32_t value, Buffer *code);

void cg_emit_expr(const IrExpr *expr, Buffer *code, CgPushInt push_int, void *ctx);
int cg_expr_stack(const IrExpr *expr);

#endif
