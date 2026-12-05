#ifndef CODEGEN_H
#define CODEGEN_H

#include "csg.h"
#include "ir.h"

typedef struct {
    void *opaque;
    const IrProgram *program;
    void (*push_int)(void *ctx, int32_t value, Buffer *code);
    void (*push_string)(void *ctx, const char *text, Buffer *code);
    void (*getstatic_out)(void *ctx, Buffer *code);
    void (*invoke_println)(void *ctx, Buffer *code, IrType type);
    void (*invoke_static)(void *ctx, Buffer *code, const IrMethod *method);
} CgEnv;

void cg_reset_error(void);
int cg_had_error(void);
const IrMethod *cg_find_method(const IrProgram *program, const char *name);
IrType cg_expr_type(const IrExpr *expr, const IrProgram *program, const IrMethod *method);
void cg_emit_stmts(const IrMethod *method, Buffer *code, const CgEnv *env);
int cg_expr_stack(const IrExpr *expr);
int cg_stmts_stack(const IrStmt *stmts, int count);
int cg_stmts_have_return(const IrStmt *stmts, int count);

#endif
