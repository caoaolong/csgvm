#ifndef IR_H
#define IR_H

#include <stdint.h>

typedef enum {
    EX_INT,
    EX_LONG,      /* long 字面量 */
    EX_FLOAT,     /* float 字面量 */
    EX_DOUBLE,    /* double 字面量 */
    EX_STRING,
    EX_LOCAL,
    EX_BIN,
    EX_NEG,
    EX_BITNOT,    /* ~operand → iconst_m1 + ixor */
    EX_CMP,
    EX_CALL,
    EX_BOOL,
    EX_NOT,
    EX_LOGIC,
    EX_COND,          /* u.cond：条件与两个分支，结果类型为 cond.type */
    EX_INCDEC,        /* u.incdec：左值读改写与前缀/后缀结果 */
    EX_NEW_ARRAY,     /* u.new_array：elem_type + size */
    EX_ARRAY_INIT,    /* u.array_init：{ ... } 数组初始化器 */
    EX_ASSIGN,        /* u.assign：赋值表达式（结果留在栈上） */
    EX_SWITCH,        /* u.switch_expr：switch 表达式，结果存入局部槽后读回 */
    EX_ARRAY_LOAD,    /* u.at：array[index] */
    EX_ARRAY_LENGTH,  /* u.operand：array，结果为 int */
    EX_STATIC,        /* 本类静态字段读取：u.field.object == NULL */
    EX_NEW,           /* new 本类：无额外载荷 */
    EX_FIELD,         /* 实例字段读取：u.field.object != NULL */
    EX_CONCAT,        /* u.concat：parts 依次拼成 String（invokedynamic） */
    EX_LAMBDA,        /* lambda / 方法引用：捕获值 + invokedynamic 到 LambdaMetafactory */
    EX_INSTANCEOF,    /* u.typeop：operand + 目标类二进制名 */
    EX_CAST,          /* u.typeop：operand + 目标类二进制名 */
    EX_NULL,          /* aconst_null */
    EX_CLASS_LIT      /* u.string：CONSTANT_Class 二进制名（如 Foo / I / [I） */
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
    OP_REM,
    OP_AND,
    OP_OR,
    OP_XOR,
    OP_SHL,
    OP_SHR,
    OP_USHR
} IrBinOp;

typedef enum {
    CMP_LT,
    CMP_LE,
    CMP_GT,
    CMP_GE,
    CMP_EQ,
    CMP_NE
} IrCmpOp;

/* 与 AstAccess 对齐的访问级别；Lower 直接按值搬运，classfile 据此写 access_flags */
typedef enum {
    IR_ACCESS_PACKAGE = 0,
    IR_ACCESS_PUBLIC = 1,
    IR_ACCESS_PROTECTED = 2,
    IR_ACCESS_PRIVATE = 3
} IrAccess;

/* 与 AstCallKind 对齐 */
typedef enum {
    IR_CALL_VIRTUAL = 0,     /* invokevirtual */
    IR_CALL_SPECIAL = 1,     /* invokespecial */
    IR_CALL_STATIC = 2,      /* invokestatic */
    IR_CALL_INTERFACE = 3    /* invokeinterface：接收者静态类型是接口 */
} IrCallKind;

typedef enum {
    TY_VOID,
    TY_INT,
    TY_STRING,
    TY_STRING_ARRAY,
    TY_INT_ARRAY,
    TY_BOOL,
    TY_OBJECT,            /* 本类引用 */
    TY_BYTE,              /* 仅 newarray 元素标记 */
    TY_CHAR,
    TY_SHORT,
    TY_BYTE_ARRAY,
    TY_CHAR_ARRAY,
    TY_SHORT_ARRAY,
    TY_INT_ARRAY2,
    TY_BYTE_ARRAY2,
    TY_CHAR_ARRAY2,
    TY_SHORT_ARRAY2,
    TY_STRING_ARRAY2,
    TY_LONG,
    TY_LONG_ARRAY,
    TY_FLOAT,
    TY_FLOAT_ARRAY,
    TY_DOUBLE,
    TY_DOUBLE_ARRAY,
    TY_LONG_ARRAY2,
    TY_FLOAT_ARRAY2,
    TY_DOUBLE_ARRAY2,
    TY_REF_ARRAY,         /* 引用数组；组件类名见 IrParam/locals 的 type_cls */
    TY_REF_ARRAY2,
    TY_INT_ARRAY3,
    TY_BYTE_ARRAY3,
    TY_CHAR_ARRAY3,
    TY_SHORT_ARRAY3,
    TY_STRING_ARRAY3,
    TY_LONG_ARRAY3,
    TY_FLOAT_ARRAY3,
    TY_DOUBLE_ARRAY3,
    TY_REF_ARRAY3,
    TY_BOOL_ARRAY,
    TY_BOOL_ARRAY2,
    TY_BOOL_ARRAY3
} IrType;

/* 类别 1 占 1 槽；long/double（类别 2）占 2 槽 */
static inline int ir_type_slots(IrType type) {
    return (type == TY_LONG || type == TY_DOUBLE) ? 2 : 1;
}

/* 数组的元素类型；三维/二维外层元素是低一维数组；一维元素保留窄整数 IR 类型。 */
static inline IrType ir_element_type(IrType type) {
    if (type == TY_INT_ARRAY3) return TY_INT_ARRAY2;
    if (type == TY_BYTE_ARRAY3) return TY_BYTE_ARRAY2;
    if (type == TY_CHAR_ARRAY3) return TY_CHAR_ARRAY2;
    if (type == TY_SHORT_ARRAY3) return TY_SHORT_ARRAY2;
    if (type == TY_STRING_ARRAY3) return TY_STRING_ARRAY2;
    if (type == TY_LONG_ARRAY3) return TY_LONG_ARRAY2;
    if (type == TY_FLOAT_ARRAY3) return TY_FLOAT_ARRAY2;
    if (type == TY_DOUBLE_ARRAY3) return TY_DOUBLE_ARRAY2;
    if (type == TY_REF_ARRAY3) return TY_REF_ARRAY2;
    if (type == TY_BOOL_ARRAY3) return TY_BOOL_ARRAY2;
    if (type == TY_BOOL_ARRAY2) return TY_BOOL_ARRAY;
    if (type == TY_INT_ARRAY2) return TY_INT_ARRAY;
    if (type == TY_BYTE_ARRAY2) return TY_BYTE_ARRAY;
    if (type == TY_CHAR_ARRAY2) return TY_CHAR_ARRAY;
    if (type == TY_SHORT_ARRAY2) return TY_SHORT_ARRAY;
    if (type == TY_STRING_ARRAY2) return TY_STRING_ARRAY;
    if (type == TY_LONG_ARRAY2) return TY_LONG_ARRAY;
    if (type == TY_FLOAT_ARRAY2) return TY_FLOAT_ARRAY;
    if (type == TY_DOUBLE_ARRAY2) return TY_DOUBLE_ARRAY;
    if (type == TY_REF_ARRAY2) return TY_REF_ARRAY;
    if (type == TY_LONG_ARRAY) return TY_LONG;
    if (type == TY_FLOAT_ARRAY) return TY_FLOAT;
    if (type == TY_DOUBLE_ARRAY) return TY_DOUBLE;
    if (type == TY_INT_ARRAY) return TY_INT;
    if (type == TY_BYTE_ARRAY) return TY_BYTE;
    if (type == TY_CHAR_ARRAY) return TY_CHAR;
    if (type == TY_SHORT_ARRAY) return TY_SHORT;
    if (type == TY_STRING_ARRAY) return TY_STRING;
    if (type == TY_BOOL_ARRAY) return TY_BOOL;
    if (type == TY_REF_ARRAY) return TY_OBJECT;
    return TY_VOID;
}

static inline int ir_is_array(IrType type) {
    return type == TY_INT_ARRAY || type == TY_STRING_ARRAY ||
           type == TY_BYTE_ARRAY || type == TY_CHAR_ARRAY ||
           type == TY_SHORT_ARRAY || type == TY_LONG_ARRAY ||
           type == TY_FLOAT_ARRAY || type == TY_DOUBLE_ARRAY ||
           type == TY_INT_ARRAY2 ||
           type == TY_BYTE_ARRAY2 || type == TY_CHAR_ARRAY2 ||
           type == TY_SHORT_ARRAY2 || type == TY_STRING_ARRAY2 ||
           type == TY_LONG_ARRAY2 || type == TY_FLOAT_ARRAY2 ||
           type == TY_DOUBLE_ARRAY2 ||
           type == TY_REF_ARRAY || type == TY_REF_ARRAY2 ||
           type == TY_INT_ARRAY3 ||
           type == TY_BYTE_ARRAY3 || type == TY_CHAR_ARRAY3 ||
           type == TY_SHORT_ARRAY3 || type == TY_STRING_ARRAY3 ||
           type == TY_LONG_ARRAY3 || type == TY_FLOAT_ARRAY3 ||
           type == TY_DOUBLE_ARRAY3 || type == TY_REF_ARRAY3 ||
           type == TY_BOOL_ARRAY || type == TY_BOOL_ARRAY2 ||
           type == TY_BOOL_ARRAY3;
}

/* 字符串字段由 IR 拥有，ir_free 统一释放 */
typedef struct IrExpr IrExpr;
struct IrExpr {
    IrExprKind kind;
    IrType local_type;   /* EX_LOCAL 的静态类型，解析期已确定 */
    union {
        int32_t int_value;
        int64_t long_value;
        float float_value;
        double double_value;
        char *string;
        int slot;
        struct { IrBinOp op; IrExpr *lhs, *rhs; } bin;
        struct {
            IrCmpOp op;
            IrExpr *lhs, *rhs;
            int is_ref;       /* 1=引用比较 / 判空，0=数值比较 */
        } cmp;
        struct { IrLogicOp op; IrExpr *lhs, *rhs; } logic;
        struct {
            IrExpr *cond;
            IrExpr *then_expr;
            IrExpr *else_expr;
            IrType type;
        } cond;
        struct {
            IrExpr *target;   /* EX_LOCAL/STATIC/FIELD/ARRAY_LOAD */
            IrType var_type;
            IrType update_type;
            int delta;        /* +1 / -1 */
            int prefix;
        } incdec;
        IrExpr *operand;
        struct {
            char *owner;      /* 限定类名，NULL 表示本类 */
            char *decl_owner; /* 声明该方法的类：invokevirtual/invokestatic 的目标 */
            char *name;
            char *desc;       /* 方法描述符 */
            IrExpr *receiver; /* 实例调用接收者 */
            IrExpr **args;
            int arg_count;
            int invoke_kind;  /* IrCallKind：virtual / special / static / interface */
            int owner_iface;  /* 1=owner 是接口：静态调用用 InterfaceMethodref */
            int varargs_pack_from; /* >=0：打包尾部实参为数组；-1=否 */
            IrType varargs_elem;   /* 打包元素类型 */
            char *varargs_elem_cls; /* 引用元素类名，可 NULL */
            char *checked_return_cls; /* 泛型返回细化后需要插入 checkcast 的类名 */
        } call;
        struct {
            IrType elem_type;
            char *elem_cls; /* 引用元素类二进制名；基本类型为 NULL */
            IrExpr *size;
            IrExpr *size2; /* 矩形第二维；锯齿为 NULL */
            IrExpr *size3; /* 矩形第三维；不足三维或该维锯齿为 NULL */
            int dims;      /* 结果数组维度：1..3（含锯齿） */
            IrExpr *init;  /* 非空：`new T[]{...}` 的初始化器表达式 */
        } new_array;
        struct { IrExpr *array; IrExpr *index; } at;
        struct { IrExpr *operand; char *type_name; int slot; } typeop; /* INSTANCEOF / CAST；slot>=0 表示模式绑定目标 */
        struct { IrExpr **parts; int count; } concat;
        struct {
            char *iface;       /* 目标函数式接口二进制名 */
            char *sam_name;    /* 抽象方法名（invokedynamic 的 name） */
            char *sam_desc;    /* 擦除 SAM 描述符 */
            char *inst_desc;   /* 捕获实参特化后的 instantiatedMethodType */
            char *impl_owner;  /* 实现方法声明类 */
            char *impl_name;
            char *impl_desc;
            int ref_kind;      /* JVMS MethodHandle reference_kind */
            int impl_owner_iface; /* 1=impl_owner 是接口 */
            IrExpr **captures; /* lambda 捕获值；方法引用的绑定接收者也是捕获 */
            char **cap_descs;  /* 与 captures 平行：JVM 描述符（indy 参数类型） */
            int capture_count;
        } lambda;
        struct {
            IrExpr *object; /* EX_FIELD 接收者；EX_STATIC 为 NULL */
            char *name;
            char *owner;    /* 字段声明类；NULL 表示本类 */
            IrType type;
            char *desc;     /* 字段擦除描述符 */
            char *checkcast_cls; /* 泛型字段细化后读取补的 checkcast */
        } field;
        struct {
            IrType elem_type;
            char *elem_cls;
            int rank;
            IrExpr **items;
            int count;
        } array_init;
        struct {
            IrExpr *target;
            IrExpr *value;
            IrType type;
            IrType compound_type;
            int compound_op;
        } assign;
        struct {
            struct IrStmt *stmt;
            int slot;
            IrType type;
        } switch_expr;
        struct {
            char *cls;      /* 被实例化的类名 */
            char *desc;     /* 构造器描述符，sema 按实参选定 */
            IrExpr **args;
            int arg_count;
            int varargs_pack_from;
            IrType varargs_elem;
            char *varargs_elem_cls;
        } new_object;
    } u;
};

typedef enum {
    ST_RETURN,
    ST_PRINT,
    ST_DECL,
    ST_ASSIGN,
    ST_IF,
    ST_WHILE,
    ST_DO,            /* do then_block while (expr); */
    ST_FOR,           /* for_init_block; cond; then_block; for_update_block */
    ST_LABEL,         /* label: 语句块（非循环/switch 的可跳出标签） */
    ST_BLOCK,
    ST_EXPR,
    ST_ARRAY_STORE,   /* array[index] = expr */
    ST_STATIC_STORE,  /* 本类静态字段写入：field_name + expr */
    ST_FIELD_STORE,   /* 实例字段写入：object + field_name + expr */
    ST_YIELD,         /* switch 表达式 yield：expr 存入 slot 并跳到 switch 出口 */
    ST_CTOR_CALL,     /* 构造器链：aload_0 + args + invokespecial <init> */
    ST_SWITCH,
    ST_BREAK,
    ST_CONTINUE,      /* continue [label] */
    ST_TRY,
    ST_THROW,
    ST_MONITORENTER, /* expr：锁对象 */
    ST_MONITOREXIT
} IrStmtKind;

typedef struct IrStmt IrStmt;
typedef struct {
    IrStmt *items;
    int count;
} IrBlock;

typedef struct {
    char **type_names; /* 同一 handler 的异常表类型；multi-catch 可有多个 */
    int type_count;
    char *var_name;
    IrBlock body;
    int slot; /* catch 变量局部槽 */
} IrCatch;

typedef struct {
    int slot;       /* 资源对象局部槽 */
    IrExpr *init;   /* 声明的初始化表达式；is_var_ref 时 NULL */
} IrResource;

typedef struct {
    int32_t value;
    int is_default;
    IrBlock body;
} IrSwitchCase;

struct IrStmt {
    IrStmtKind kind;
    int slot;
    int print_err;    /* ST_PRINT：0=System.out，1=System.err */
    int print_no_newline; /* ST_PRINT：1=print（不换行），0=println */
    int is_switch_expr; /* ST_SWITCH：1=switch 表达式，缺省分支须抛异常而非落入出口 */
    IrType type;      /* 声明/赋值的目标类型 */
    IrType compound_type; /* 复合赋值提升后的运算类型；TY_VOID 表示非复合 */
    int compound_op;  /* 复合赋值 opcode 语义（AstBinOp 值）；-1=普通赋值 */
    int line;
    int col;
    char *field_name; /* ST_STATIC_STORE / ST_FIELD_STORE：字段名 */
    char *field_desc; /* ST_STATIC_STORE / ST_FIELD_STORE：字段描述符 */
    char *field_owner;/* ST_STATIC_STORE / ST_FIELD_STORE：声明类 */
    IrExpr *expr;
    IrExpr *array;    /* ST_ARRAY_STORE：被写入的数组 */
    IrExpr *index;    /* ST_ARRAY_STORE：下标 */
    IrExpr *index2;   /* ST_ARRAY_STORE：二维/三维元素写入的第二下标；NULL=一维 */
    IrExpr *index3;   /* ST_ARRAY_STORE：三维元素写入的第三下标；NULL=不足三维 */
    IrExpr *object;   /* ST_FIELD_STORE：接收者 */
    /* ST_CTOR_CALL */
    char *ctor_owner; /* 目标类：this(...) 是本类，super(...) 是直接父类 */
    char *ctor_desc;  /* 构造器描述符 */
    int ctor_varargs_pack_from;
    IrType ctor_varargs_elem;
    char *ctor_varargs_elem_cls;
    IrExpr **args;
    int arg_count;
    IrBlock then_block;
    IrBlock else_block;
    /* ST_FOR：init/update 各自成块，_then_block 为循环体 */
    IrBlock for_init_block;
    IrBlock for_update_block;
    IrExpr *for_cond;
    /* ST_BREAK / ST_CONTINUE / ST_LABEL 的目标或名称 */
    char *label;
    /* ST_WHILE / ST_DO / ST_FOR / ST_SWITCH 可带多个别名标签（嵌套标签） */
    char **labels;
    int label_count;
    /* ST_SWITCH */
    IrSwitchCase *cases;
    int case_count;
    /* ST_TRY */
    IrCatch *catches;
    int catch_count;
    IrBlock finally_block; /* has_finally 时有效 */
    int has_finally;
    int finally_slot; /* has_finally：any-handler 暂存异常的局部槽 */
    IrResource *resources; /* try-with-resources（可空） */
    int resource_count;
    int resource_exc_slot; /* resource any-handler 暂存异常 */
};

typedef struct {
    char **names;
    IrType *types;
    char **type_cls;  /* 与 types 平行：OBJECT/REF_ARRAY* 的类或组件名 */
    int count;        /* 当前作用域链可见的变量数 */
    int max_count;    /* 历史峰值，用于 max_locals */
    int cap;
    int base;
} IrLocals;

typedef struct IrAnnoValue IrAnnoValue;
struct IrAnnoValue {
    char tag;      /* JVM element_value tag: B C D F I J S Z s e c @ [ */
    char *str;     /* s: UTF8 值；e: 枚举类型描述符；c: 类二进制名 */
    char *name;    /* e: 枚举常量名 */
    int32_t i;
    int64_t l;
    float f;
    double d;
    struct IrAnno *anno;
    IrAnnoValue **items;
    int item_count;
};

typedef struct {
    char *name;
    IrAnnoValue *value;
} IrAnnoElem;

typedef struct IrAnno {
    char *type_desc; /* 注解类型描述符，如 Lpkg/A; */
    IrAnnoElem *elems;
    int elem_count;
    int visibility;  /* 1=RuntimeVisible, 0=RuntimeInvisible, -1=不输出 */
} IrAnno;

typedef struct IrTypeAnno {
    int target_type;   /* JVM type_annotation target_type */
    int target_index;  /* formal parameter index / throws index */
    unsigned char type_path[24]; /* JVM type_path 字节串（成对 kind,index） */
    int type_path_len;
    IrAnno *anno;
} IrTypeAnno;

typedef struct {
    char *name;
    IrType type;
    char *type_cls;   /* OBJECT/REF_ARRAY* 的类或组件名 */
    IrAnno **annos;
    int anno_count;
} IrParam;

typedef struct {
    char *name;
    int line;
    int col;
    IrType return_type;
    IrParam *params;
    int param_count;
    int is_static;
    int is_abstract;  /* 1=抽象方法：没有 Code 属性 */
    int is_native;    /* 1=native 方法：ACC_NATIVE，没有 Code 属性 */
    int scratch_slot; /* 代码生成保留的返回值暂存槽（宽 2 槽） */
    int is_synchronized; /* 1=ACC_SYNCHRONIZED；由 VM 在进出方法时加解锁 */
    int is_varargs;      /* 1=ACC_VARARGS：末参数为数组的可变参数方法 */
    int is_bridge;       /* P2.4：ACC_BRIDGE | ACC_SYNTHETIC */
    int access;       /* AstAccess：写出 class 文件时的访问标志 */
    char *desc;       /* 方法描述符，Lower 按 AST 类型算好 */
    char *signature;  /* P2.4：JVM Signature 属性文本（可空） */
    char **throws_names; /* throws 子句声明的异常类型二进制名 */
    int throws_count;
    IrLocals locals;
    IrStmt *stmts;
    int stmt_count;
    /* 模式 instanceof 绑定槽：方法入口（构造器在 super()/this() 之后）
       统一置 null，保证各汇合点的局部类型稳定。 */
    int *pattern_slots;
    int pattern_slot_count;
    int pattern_slot_cap;
    IrAnno **annos;
    int anno_count;
    IrTypeAnno *type_annos;
    int type_anno_count;
    IrAnnoValue *default_value; /* @interface 元素默认值（可空） */
} IrMethod;

typedef struct {
    char *name;
    IrType type;
    int is_static;
    int is_final;     /* ACC_FINAL */
    int is_enum_constant; /* ACC_ENUM：枚举常量字段 */
    int access;       /* AstAccess */
    char *desc;       /* 字段描述符 */
    char *signature;  /* P2.4：字段 Signature 属性文本（可空） */
    IrAnno **annos;
    int anno_count;
    IrTypeAnno *type_annos;
    int type_anno_count;
    char *const_str;  /* 非 NULL：static final String 编译期常量，写 ConstantValue */
} IrField;

typedef struct {
    char *name;
    char *super_name; /* NULL 表示 java/lang/Object */
    char **ifaces;    /* 直接父接口（类的 implements / 接口的 extends） */
    int iface_count;
    int is_interface;
    int is_public;
    int is_final;
    int is_abstract;
    int is_enum;
    int is_annotation;
    int is_static_nested;
} IrTypeDecl;

typedef struct {
    char *name;
    char *desc;
    char *signature; /* P2.4：Record 组件 Signature（可空） */
    IrAnno **annos;
    int anno_count;
} IrRecordComponent;

typedef struct {
    char *class_name;
    char *super_name; /* NULL 表示 java/lang/Object */
    char **ifaces;    /* 直接父接口（类的 implements / 接口的 extends） */
    int iface_count;
    const char *src_name;
    const char *classpath; /* 借用编译器命令行 classpath，不随 IR 释放 */
    int is_public;    /* 顶层类型访问级别：public 或包可见 */
    int is_interface; /* 1=接口：ACC_INTERFACE | ACC_ABSTRACT，方法默认抽象 */
    int is_abstract;  /* 1=抽象类：ACC_ABSTRACT */
    int is_enum;      /* 1=枚举类：ACC_ENUM */
    char *signature;  /* P2.4：类 Signature 属性文本（可空） */
    IrField *fields;
    int field_count;
    IrMethod *methods;
    int method_count;
    IrTypeDecl *type_decls; /* 同一源文件内全部类型，供 StackMap 层次合并 */
    int type_decl_count;
    /* 1=type_decls 是共享类型表的借用（lower_set_shared_type_table 装上），
       ir_free 跳过释放；0=自建自有，ir_free 全量释放。 */
    int type_decls_borrowed;
    /* EnclosingMethod 属性（匿名类/局部类）：外层类名 + 方法名/描述符 */
    char *enclosing_class;
    char *enclosing_method;
    char *enclosing_desc;
    int is_annotation; /* 1=@interface：ACC_ANNOTATION */
    int is_final;      /* ACC_FINAL */
    int is_record;     /* 1=record：输出 Record 属性 */
    IrRecordComponent *record_components;
    int record_component_count;
    int is_sealed;     /* 1=sealed：输出 PermittedSubclasses */
    char **permit_names;
    int permit_count;
    IrAnno **annos;
    int anno_count;
} IrProgram;

IrExpr *ir_alloc_expr();

void ir_free(IrProgram *program);

#endif
