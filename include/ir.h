#ifndef IR_H
#define IR_H

#include <stdint.h>

#define IR_MAX_STMTS 64
#define IR_MAX_LOCALS 64
#define IR_MAX_NAME 64
#define IR_MAX_EXPR_NODES 512

typedef enum {
    EX_INT,
    EX_LOCAL,
    EX_BIN,
    EX_NEG
} IrExprKind;

typedef enum {
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_REM
} IrBinOp;

typedef struct IrExpr IrExpr;
struct IrExpr {
    IrExprKind kind;
    union {
        int32_t int_value;
        int slot;
        struct { IrBinOp op; IrExpr *lhs, *rhs; } bin;
        IrExpr *operand;
    } u;
};

typedef enum {
    ST_RETURN,
    ST_PRINT,
    ST_DECL,
    ST_ASSIGN
} IrStmtKind;

typedef struct {
    IrStmtKind kind;
    int slot;
    IrExpr *expr;
} IrStmt;

typedef struct {
    char names[IR_MAX_LOCALS][IR_MAX_NAME];
    int count;
    int base;
} IrLocals;

typedef struct {
    char method_name[64];
    int has_string_args;
    int returns_int;
    IrLocals locals;
    IrStmt stmts[IR_MAX_STMTS];
    int stmt_count;
} IrMethod;

typedef struct {
    char class_name[128];
    IrMethod method;
} IrProgram;

#endif
