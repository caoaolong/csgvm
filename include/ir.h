#ifndef IR_H
#define IR_H

#include <stdint.h>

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

/* 字符串字段由 IR 拥有，ir_free 统一释放 */
typedef struct IrExpr IrExpr;
struct IrExpr {
    IrExprKind kind;
    IrType local_type;   /* EX_LOCAL 的静态类型，解析期已确定 */
    union {
        int32_t int_value;
        char *string;
        int slot;
        struct { IrBinOp op; IrExpr *lhs, *rhs; } bin;
        struct { IrCmpOp op; IrExpr *lhs, *rhs; } cmp;
        struct { IrLogicOp op; IrExpr *lhs, *rhs; } logic;
        IrExpr *operand;
        struct { char *name; IrExpr **args; int arg_count; } call;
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
    IrType type;      /* 声明/赋值的目标类型 */
    int line;
    int col;
    IrExpr *expr;
    IrBlock then_block;
    IrBlock else_block;
};

typedef struct {
    char **names;
    IrType *types;
    int count;        /* 当前作用域链可见的变量数 */
    int max_count;    /* 历史峰值，用于 max_locals */
    int cap;
    int base;
} IrLocals;

typedef struct {
    char *name;
    IrType type;
} IrParam;

typedef struct {
    char *name;
    int line;
    int col;
    IrType return_type;
    IrParam *params;
    int param_count;
    IrLocals locals;
    IrStmt *stmts;
    int stmt_count;
} IrMethod;

typedef struct {
    char *class_name;
    const char *src_name;
    IrMethod *methods;
    int method_count;
} IrProgram;

/* 表达式统一由 IR 分配 */
IrExpr *ir_alloc_expr(void);
/* 深释放整棵程序树，传 NULL 安全 */
void ir_free(IrProgram *program);

#endif
