#ifndef IR_H
#define IR_H

#include <stdint.h>

#define IR_MAX_STMTS 64

typedef enum {
    IR_STMT_RETURN_INT,
    IR_STMT_PRINT_INT
} IrStmtKind;

typedef struct {
    IrStmtKind kind;
    int32_t value;
} IrStmt;

typedef struct {
    char method_name[64];
    int has_string_args;
    int returns_int;
    IrStmt stmts[IR_MAX_STMTS];
    int stmt_count;
} IrMethod;

typedef struct {
    char class_name[128];
    IrMethod method;
} IrProgram;

#endif
