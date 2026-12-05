#ifndef IR_H
#define IR_H

#include <stdint.h>

#define IR_MAX_STMTS 64
#define IR_MAX_LOCALS 64
#define IR_MAX_NAME 64
#define IR_MAX_TEXT 128
#define IR_MAX_EXPR_NODES 512
#define IR_MAX_METHODS 16
#define IR_MAX_PARAMS 8

typedef enum {
    EX_INT,
    EX_STRING,
    EX_LOCAL,
    EX_BIN,
    EX_NEG,
    EX_CMP,
    EX_CALL,
    EX_BOOL,
    EX_NOT,
    EX_LOGIC
} IrExprKind;

typedef enum {
    LOGI_AND,
    LOGI_OR
} IrLogicOp;

typedef enum {
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_REM
} IrBinOp;

typedef enum {
    CMP_LT,
    CMP_LE,
    CMP_GT,
    CMP_GE,
    CMP_EQ,
    CMP_NE
} IrCmpOp;

typedef enum {
    TY_VOID,
    TY_INT,
    TY_STRING,
    TY_STRING_ARRAY,
    TY_BOOL
} IrType;

typedef struct IrExpr IrExpr;
struct IrExpr {
    IrExprKind kind;
    union {
        int32_t int_value;
        char string[IR_MAX_TEXT];
        int slot;
        struct { IrBinOp op; IrExpr *lhs, *rhs; } bin;
        struct { IrCmpOp op; IrExpr *lhs, *rhs; } cmp;
        struct { IrLogicOp op; IrExpr *lhs, *rhs; } logic;
        IrExpr *operand;
        struct { char name[IR_MAX_NAME]; IrExpr **args; int arg_count; } call;
    } u;
};

typedef enum {
    ST_RETURN,
    ST_PRINT,
    ST_DECL,
    ST_ASSIGN,
    ST_IF,
    ST_WHILE,
    ST_BLOCK,
    ST_EXPR
} IrStmtKind;

typedef struct IrStmt IrStmt;
typedef struct {
    IrStmt *items;
    int count;
} IrBlock;

struct IrStmt {
    IrStmtKind kind;
    int slot;
    IrExpr *expr;
    IrBlock then_block;
    IrBlock else_block;
};

typedef struct {
    char names[IR_MAX_LOCALS][IR_MAX_NAME];
    IrType types[IR_MAX_LOCALS];
    int count;
    int base;
} IrLocals;

typedef struct {
    char name[IR_MAX_NAME];
    IrType type;
} IrParam;

typedef struct {
    char name[IR_MAX_NAME];
    IrType return_type;
    IrParam params[IR_MAX_PARAMS];
    int param_count;
    IrLocals locals;
    IrStmt stmts[IR_MAX_STMTS];
    int stmt_count;
} IrMethod;

typedef struct {
    char class_name[128];
    IrMethod methods[IR_MAX_METHODS];
    int method_count;
} IrProgram;

#endif
