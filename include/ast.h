#ifndef AST_H
#define AST_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 源码级类型种类；取值与 IrType 对齐，便于 Lower 直接转换 */
typedef enum {
    AST_TY_VOID,
    AST_TY_INT,
    AST_TY_STRING,
    AST_TY_STRING_ARRAY,
    AST_TY_INT_ARRAY,
    AST_TY_BOOL,
    AST_TY_OBJECT          /* 类类型引用，具体类名见 AstTypeRef.cls */
} AstType;

/* 源码级类型：种类 + 类名。
   只有 AST_TY_OBJECT 需要类名（引用类型），其余内建类型 cls 恒为 NULL。
   cls 借用 AstProgram 持有的类名（类声明或类型表里的字符串），本结构不负责释放。 */
typedef struct {
    AstType kind;
    const char *cls;
} AstTypeRef;

static inline AstTypeRef ast_ty_builtin(AstType kind) {
    AstTypeRef t;
    t.kind = kind;
    t.cls = NULL;
    return t;
}

static inline AstTypeRef ast_ty_object(const char *cls) {
    AstTypeRef t;
    t.kind = AST_TY_OBJECT;
    t.cls = cls;
    return t;
}

static inline int ast_ty_is_array(AstTypeRef t) {
    return t.kind == AST_TY_INT_ARRAY || t.kind == AST_TY_STRING_ARRAY;
}

/* 数组的元素类型；非数组返回 VOID */
static inline AstTypeRef ast_ty_element(AstTypeRef t) {
    if (t.kind == AST_TY_INT_ARRAY) return ast_ty_builtin(AST_TY_INT);
    if (t.kind == AST_TY_STRING_ARRAY) return ast_ty_builtin(AST_TY_STRING);
    return ast_ty_builtin(AST_TY_VOID);
}

typedef enum {
    AST_OP_ADD,
    AST_OP_SUB,
    AST_OP_MUL,
    AST_OP_DIV,
    AST_OP_REM
} AstBinOp;

typedef enum {
    AST_CMP_LT,
    AST_CMP_LE,
    AST_CMP_GT,
    AST_CMP_GE,
    AST_CMP_EQ,
    AST_CMP_NE
} AstCmpOp;

typedef enum {
    AST_LOGI_AND,
    AST_LOGI_OR
} AstLogicOp;

typedef enum {
    AST_EX_INT,
    AST_EX_STRING,
    AST_EX_NAME,          /* 标识符，尚未绑定 slot */
    AST_EX_BIN,
    AST_EX_NEG,
    AST_EX_CMP,
    AST_EX_CALL,
    AST_EX_BOOL,
    AST_EX_NOT,
    AST_EX_LOGIC,
    AST_EX_NEW_ARRAY,
    AST_EX_ARRAY_LOAD,
    AST_EX_ARRAY_LENGTH,
    AST_EX_NEW_OBJECT,     /* new Foo()：类型见 e->ty */
    AST_EX_FIELD           /* obj.field 实例字段读取 */
} AstExprKind;

typedef struct AstExpr AstExpr;
struct AstExpr {
    AstExprKind kind;
    int line;
    int col;
    AstTypeRef ty;        /* 语义分析填写；Parser 置 VOID（new 会先填类名） */
    union {
        int32_t int_value;
        char *string;       /* 已解码的字符串字面量 */
        struct {
            char *name;
            int is_field;   /* sema：0=局部，1=静态字段，2=实例字段（简单名） */
        } name;             /* AST_EX_NAME */
        struct { AstBinOp op; AstExpr *lhs, *rhs; } bin;
        struct { AstCmpOp op; AstExpr *lhs, *rhs; } cmp;
        struct { AstLogicOp op; AstExpr *lhs, *rhs; } logic;
        AstExpr *operand;
        struct {
            char *owner;      /* 限定类名（静态调用），NULL 表示本类或接收者调用 */
            char *decl_owner; /* sema 解析出的声明类：invokevirtual 的目标类 */
            char *name;
            char *desc;       /* 方法描述符，sema 填写 */
            AstExpr *receiver; /* 显式接收者；NULL 表示无 */
            AstExpr **args;
            int arg_count;
        } call;
        struct { AstTypeRef elem_type; AstExpr *size; } new_array;
        struct { AstExpr *array; AstExpr *index; } at;
        struct {
            AstExpr *object;
            char *name;
            char *decl_owner; /* sema 解析出的字段声明类 */
        } field;              /* AST_EX_FIELD */
    } u;
};

typedef enum {
    AST_ST_RETURN,
    AST_ST_PRINT,
    AST_ST_DECL,
    AST_ST_ASSIGN,
    AST_ST_IF,
    AST_ST_WHILE,
    AST_ST_FOR,
    AST_ST_BLOCK,
    AST_ST_EXPR,
    AST_ST_ARRAY_STORE,
    AST_ST_FIELD_STORE     /* obj.field = expr */
} AstStmtKind;

typedef struct AstStmt AstStmt;
typedef struct {
    AstStmt *items;
    int count;
} AstBlock;

struct AstStmt {
    AstStmtKind kind;
    int line;
    int col;
    AstTypeRef type;      /* DECL / ASSIGN / ARRAY_STORE 的声明或目标元素类型 */
    char *name;           /* DECL / ASSIGN / ARRAY_STORE 的目标名字 */
    char *field_owner;    /* 字段写入的目标类（sema 解析出的声明类） */
    int name_is_field;    /* ASSIGN：0=局部，1=静态字段，2=实例字段（sema 填写） */
    AstExpr *expr;        /* 右值 / 条件 / return / print / call */
    AstExpr *index;       /* ARRAY_STORE 下标 */
    AstExpr *object;      /* FIELD_STORE 接收者 */
    AstBlock then_block;
    AstBlock else_block;
    /* AST_ST_FOR */
    AstStmt *for_init;    /* 可选，所有权在本节点 */
    AstExpr *for_cond;    /* 可选；NULL 表示恒真 */
    AstStmt *for_update;  /* 可选 */
    AstBlock for_body;
};

typedef struct {
    char *name;
    AstTypeRef type;
} AstParam;

typedef struct {
    char *name;
    int line;
    int col;
    AstTypeRef return_type;
    AstParam *params;
    int param_count;
    int is_static;        /* 1=static 方法，0=实例方法 */
    int is_public;
    AstBlock body;
} AstMethod;

typedef struct {
    char *name;
    int line;
    int col;
    AstTypeRef type;
    int is_static;        /* 1=static 字段，0=实例字段 */
    int is_public;
    AstExpr *init;        /* 可选初始化表达式 */
} AstField;

/* 一个顶层类声明。一个编译单元可以有多个（javac 的 CompilationUnit 语义）。 */
typedef struct {
    char *name;           /* 二进制名（本工程没有包，等同于简单名） */
    char *super_name;     /* extends 的类名；NULL 表示 java/lang/Object */
    int is_public;
    int line;
    int col;
    AstField *fields;
    int field_count;
    AstMethod *methods;
    int method_count;
} AstClass;

typedef struct {
    const char *src_name;
    AstClass *classes;
    int class_count;
} AstProgram;

AstExpr *ast_alloc_expr(void);
void ast_free(AstProgram *program);

/* 在程序里按名查找类声明；找不到返回 NULL */
static inline const AstClass *ast_find_class(const AstProgram *p, const char *name) {
    if (!p || !name) return NULL;
    for (int i = 0; i < p->class_count; i++) {
        if (p->classes[i].name && strcmp(p->classes[i].name, name) == 0) {
            return &p->classes[i];
        }
    }
    return NULL;
}

#endif
