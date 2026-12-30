#ifndef AST_H
#define AST_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 成员访问级别（JLS 6.6）。本工程没有 package 声明，所有类同属默认包，
   因此 PACKAGE 与 PROTECTED 的「同包可见」分支总是成立；保留完整四种取值
   是为了让检查逻辑与 JLS 6.6.1/6.6.2 一一对应，将来引入包时无需改结构。 */
typedef enum {
    AST_ACCESS_PACKAGE = 0,   /* 无修饰符：包内可见 */
    AST_ACCESS_PUBLIC,
    AST_ACCESS_PROTECTED,
    AST_ACCESS_PRIVATE
} AstAccess;

/* 调用指令的语义（JVMS 6.5 的三条 invoke*）：
   VIRTUAL 走接收者实际类的动态分派，SPECIAL 静态绑定（super/private/<init>），
   STATIC 走 invokestatic。取值与 IrCallKind 对齐。 */
typedef enum {
    AST_CALL_VIRTUAL = 0,     /* invokevirtual  */
    AST_CALL_SPECIAL = 1,     /* invokespecial  */
    AST_CALL_STATIC = 2,      /* invokestatic   */
    AST_CALL_INTERFACE = 3    /* invokeinterface：接收者静态类型是接口 */
} AstCallKind;

/* 源码级类型种类；取值与 IrType 对齐，便于 Lower 直接转换 */
typedef enum {
    AST_TY_VOID,
    AST_TY_INT,
    AST_TY_STRING,
    AST_TY_STRING_ARRAY,
    AST_TY_INT_ARRAY,
    AST_TY_BOOL,
    AST_TY_OBJECT,         /* 类类型引用，具体类名见 AstTypeRef.cls */
    /* 仅作 new 的元素类型标记；不可作局部/字段类型 */
    AST_TY_BYTE,
    AST_TY_CHAR,
    AST_TY_SHORT,
    AST_TY_BYTE_ARRAY,
    AST_TY_CHAR_ARRAY,
    AST_TY_SHORT_ARRAY,
    AST_TY_INT_ARRAY2,
    AST_TY_BYTE_ARRAY2,
    AST_TY_CHAR_ARRAY2,
    AST_TY_SHORT_ARRAY2,
    AST_TY_STRING_ARRAY2,
    AST_TY_LONG,
    AST_TY_LONG_ARRAY,
    AST_TY_FLOAT,
    AST_TY_FLOAT_ARRAY,
    AST_TY_DOUBLE,
    AST_TY_DOUBLE_ARRAY,
    AST_TY_LONG_ARRAY2,
    AST_TY_FLOAT_ARRAY2,
    AST_TY_DOUBLE_ARRAY2,
    /* 引用数组：cls 为组件类二进制名（java/lang/Object、Foo、java/lang/String） */
    AST_TY_REF_ARRAY,
    AST_TY_REF_ARRAY2,
    AST_TY_INT_ARRAY3,
    AST_TY_BYTE_ARRAY3,
    AST_TY_CHAR_ARRAY3,
    AST_TY_SHORT_ARRAY3,
    AST_TY_STRING_ARRAY3,
    AST_TY_LONG_ARRAY3,
    AST_TY_FLOAT_ARRAY3,
    AST_TY_DOUBLE_ARRAY3,
    AST_TY_REF_ARRAY3,
    /* Java 数组/语法扩展（P1）：boolean 数组与局部 var（语义阶段暂不消费） */
    AST_TY_BOOL_ARRAY,
    AST_TY_BOOL_ARRAY2,
    AST_TY_BOOL_ARRAY3
} AstType;

/* 源码级类型：种类 + 类名。
   AST_TY_OBJECT / AST_TY_REF_ARRAY / AST_TY_REF_ARRAY2 需要类名（组件或引用类型），
   其余内建类型 cls 恒为 NULL。
   cls 借用 AstProgram 持有的类名或 sema 驻留字符串，本结构不负责释放。 */
typedef struct {
    AstType kind;
    const char *cls;
    /* 可选的 JVM Signature 类型串（可能含已替换的泛型实参）；
       同样借用 sema 驻留字符串，不负责释放。 */
    const char *sig;
    /* P2.4：泛型引用类型的实参文本（如 "String,? extends Number"）。
       由 parser 收集、names 解析类名，sema 统一构造成 sig。 */
    const char *type_args;
    /* 教学切片：该形参是否来自 extends/无界通配符捕获类型变量，
       此时除 null 外不能向该写入位置传值。 */
    int wildcard_write_denied;
    /* 多态目标推断使用的捕获变化：'+' extends、'-' super、'*' 无界。
       capture_arg_index 记录它位于外层泛型接口的第几个类型实参。 */
    char capture_variance;
    int capture_arg_index;
} AstTypeRef;

static inline AstTypeRef ast_ty_builtin(AstType kind) {
    AstTypeRef t;
    t.kind = kind;
    t.cls = NULL;
    t.sig = NULL;
    t.type_args = NULL;
    t.wildcard_write_denied = 0;
    t.capture_variance = 0;
    t.capture_arg_index = -1;
    return t;
}

static inline AstTypeRef ast_ty_object(const char *cls) {
    AstTypeRef t;
    t.kind = AST_TY_OBJECT;
    t.cls = cls;
    t.sig = NULL;
    t.type_args = NULL;
    t.wildcard_write_denied = 0;
    t.capture_variance = 0;
    t.capture_arg_index = -1;
    return t;
}

/* 第二参：历史 dims2（0=一维、1=二维）；传 3 表示三维 */
static inline AstTypeRef ast_ty_ref_array(const char *comp_cls, int dims2) {
    AstTypeRef t;
    if (dims2 >= 3) t.kind = AST_TY_REF_ARRAY3;
    else if (dims2) t.kind = AST_TY_REF_ARRAY2;
    else t.kind = AST_TY_REF_ARRAY;
    t.cls = comp_cls;
    t.sig = NULL;
    t.type_args = NULL;
    t.wildcard_write_denied = 0;
    t.capture_variance = 0;
    t.capture_arg_index = -1;
    return t;
}

static inline int ast_ty_is_array(AstTypeRef t) {
    return t.kind == AST_TY_INT_ARRAY || t.kind == AST_TY_STRING_ARRAY ||
           t.kind == AST_TY_BYTE_ARRAY || t.kind == AST_TY_CHAR_ARRAY ||
           t.kind == AST_TY_SHORT_ARRAY || t.kind == AST_TY_LONG_ARRAY ||
           t.kind == AST_TY_FLOAT_ARRAY || t.kind == AST_TY_DOUBLE_ARRAY ||
           t.kind == AST_TY_INT_ARRAY2 ||
           t.kind == AST_TY_BYTE_ARRAY2 || t.kind == AST_TY_CHAR_ARRAY2 ||
           t.kind == AST_TY_SHORT_ARRAY2 || t.kind == AST_TY_STRING_ARRAY2 ||
           t.kind == AST_TY_LONG_ARRAY2 || t.kind == AST_TY_FLOAT_ARRAY2 ||
           t.kind == AST_TY_DOUBLE_ARRAY2 ||
           t.kind == AST_TY_REF_ARRAY || t.kind == AST_TY_REF_ARRAY2 ||
           t.kind == AST_TY_INT_ARRAY3 ||
           t.kind == AST_TY_BYTE_ARRAY3 || t.kind == AST_TY_CHAR_ARRAY3 ||
           t.kind == AST_TY_SHORT_ARRAY3 || t.kind == AST_TY_STRING_ARRAY3 ||
           t.kind == AST_TY_LONG_ARRAY3 || t.kind == AST_TY_FLOAT_ARRAY3 ||
           t.kind == AST_TY_DOUBLE_ARRAY3 || t.kind == AST_TY_REF_ARRAY3 ||
           t.kind == AST_TY_BOOL_ARRAY || t.kind == AST_TY_BOOL_ARRAY2 ||
           t.kind == AST_TY_BOOL_ARRAY3;
}

/* 数组的元素类型；高维外层剥一层；一维元素保留 byte/short/char 源码类型。 */
static inline AstTypeRef ast_ty_element(AstTypeRef t) {
    if (t.kind == AST_TY_INT_ARRAY3) return ast_ty_builtin(AST_TY_INT_ARRAY2);
    if (t.kind == AST_TY_BYTE_ARRAY3) return ast_ty_builtin(AST_TY_BYTE_ARRAY2);
    if (t.kind == AST_TY_CHAR_ARRAY3) return ast_ty_builtin(AST_TY_CHAR_ARRAY2);
    if (t.kind == AST_TY_SHORT_ARRAY3) return ast_ty_builtin(AST_TY_SHORT_ARRAY2);
    if (t.kind == AST_TY_STRING_ARRAY3) return ast_ty_builtin(AST_TY_STRING_ARRAY2);
    if (t.kind == AST_TY_LONG_ARRAY3) return ast_ty_builtin(AST_TY_LONG_ARRAY2);
    if (t.kind == AST_TY_FLOAT_ARRAY3) return ast_ty_builtin(AST_TY_FLOAT_ARRAY2);
    if (t.kind == AST_TY_DOUBLE_ARRAY3) return ast_ty_builtin(AST_TY_DOUBLE_ARRAY2);
    if (t.kind == AST_TY_REF_ARRAY3 || t.kind == AST_TY_REF_ARRAY2 ||
        t.kind == AST_TY_REF_ARRAY) {
        AstTypeRef r = ast_ty_ref_array(t.cls, t.kind == AST_TY_REF_ARRAY3 ? 1
                                                : t.kind == AST_TY_REF_ARRAY2 ? 0 : 0);
        if (t.kind == AST_TY_REF_ARRAY && t.cls &&
            strcmp(t.cls, "java/lang/String") == 0) {
            /* 一维 String[] 元素按 String 内建类型处理（历史约定）。 */
            return ast_ty_builtin(AST_TY_STRING);
        }
        if (t.kind == AST_TY_REF_ARRAY) {
            r = ast_ty_object(t.cls);
        }
        /* 保留组件类型的泛型实参/签名（如 Class<?>[] 的元素是 Class<?>）。 */
        r.type_args = t.type_args;
        r.sig = (t.sig && t.sig[0] == '[') ? t.sig + 1 : NULL;
        return r;
    }
    if (t.kind == AST_TY_REF_ARRAY3) return ast_ty_ref_array(t.cls, 1);
    if (t.kind == AST_TY_INT_ARRAY2) return ast_ty_builtin(AST_TY_INT_ARRAY);
    if (t.kind == AST_TY_BYTE_ARRAY2) return ast_ty_builtin(AST_TY_BYTE_ARRAY);
    if (t.kind == AST_TY_CHAR_ARRAY2) return ast_ty_builtin(AST_TY_CHAR_ARRAY);
    if (t.kind == AST_TY_SHORT_ARRAY2) return ast_ty_builtin(AST_TY_SHORT_ARRAY);
    if (t.kind == AST_TY_STRING_ARRAY2) return ast_ty_builtin(AST_TY_STRING_ARRAY);
    if (t.kind == AST_TY_LONG_ARRAY2) return ast_ty_builtin(AST_TY_LONG_ARRAY);
    if (t.kind == AST_TY_FLOAT_ARRAY2) return ast_ty_builtin(AST_TY_FLOAT_ARRAY);
    if (t.kind == AST_TY_DOUBLE_ARRAY2) return ast_ty_builtin(AST_TY_DOUBLE_ARRAY);
    if (t.kind == AST_TY_REF_ARRAY2) return ast_ty_ref_array(t.cls, 0);
    if (t.kind == AST_TY_LONG_ARRAY) return ast_ty_builtin(AST_TY_LONG);
    if (t.kind == AST_TY_FLOAT_ARRAY) return ast_ty_builtin(AST_TY_FLOAT);
    if (t.kind == AST_TY_DOUBLE_ARRAY) return ast_ty_builtin(AST_TY_DOUBLE);
    if (t.kind == AST_TY_BOOL_ARRAY3) return ast_ty_builtin(AST_TY_BOOL_ARRAY2);
    if (t.kind == AST_TY_BOOL_ARRAY2) return ast_ty_builtin(AST_TY_BOOL_ARRAY);
    if (t.kind == AST_TY_BOOL_ARRAY) return ast_ty_builtin(AST_TY_BOOL);
    if (t.kind == AST_TY_INT_ARRAY) return ast_ty_builtin(AST_TY_INT);
    if (t.kind == AST_TY_BYTE_ARRAY) return ast_ty_builtin(AST_TY_BYTE);
    if (t.kind == AST_TY_CHAR_ARRAY) return ast_ty_builtin(AST_TY_CHAR);
    if (t.kind == AST_TY_SHORT_ARRAY) return ast_ty_builtin(AST_TY_SHORT);
    if (t.kind == AST_TY_STRING_ARRAY) return ast_ty_builtin(AST_TY_STRING);
    if (t.kind == AST_TY_REF_ARRAY) {
        if (t.cls && strcmp(t.cls, "java/lang/String") == 0)
            return ast_ty_builtin(AST_TY_STRING);
        return ast_ty_object(t.cls);
    }
    return ast_ty_builtin(AST_TY_VOID);
}

typedef enum {
    AST_OP_ADD,
    AST_OP_SUB,
    AST_OP_MUL,
    AST_OP_DIV,
    AST_OP_REM,
    AST_OP_AND,   /* & */
    AST_OP_OR,    /* | */
    AST_OP_XOR,   /* ^ */
    AST_OP_SHL,   /* << */
    AST_OP_SHR,   /* >> */
    AST_OP_USHR   /* >>> */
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
    AST_EX_LONG,          /* long 字面量（带 L/l 后缀） */
    AST_EX_FLOAT,         /* float 字面量（带 f/F 后缀） */
    AST_EX_DOUBLE,        /* double 字面量（裸小数或 d/D） */
    AST_EX_STRING,
    AST_EX_LAMBDA,        /* (params) -> expr / { ... }：目标类型由上下文给出 */
    AST_EX_METHOD_REF,    /* Type::m / expr::m / Type::new */
    AST_EX_NAME,          /* 标识符，尚未绑定 slot */
    AST_EX_BIN,
    AST_EX_NEG,
    AST_EX_BITNOT,    /* ~operand */
    AST_EX_CMP,
    AST_EX_CALL,
    AST_EX_BOOL,
    AST_EX_NOT,
    AST_EX_LOGIC,
    AST_EX_COND,         /* cond ? then_expr : else_expr */
    AST_EX_INCDEC,       /* ++/--；prefix 区分前缀与后缀 */
    AST_EX_NEW_ARRAY,
    AST_EX_ARRAY_LOAD,
    AST_EX_ARRAY_LENGTH,
    AST_EX_NEW_OBJECT,     /* new Foo(args)：载荷见 u.new_object */
    AST_EX_FIELD,          /* obj.field 实例字段读取 */
    AST_EX_SUPER,          /* super：以父类类型看待的 this，用于 super.m() */
    AST_EX_IFACE_SUPER,    /* I.super：同上，但限定类型是接口（JLS 15.12.1） */
    AST_EX_INSTANCEOF,     /* operand instanceof TypeName */
    AST_EX_CAST,           /* (TypeName) operand */
    AST_EX_NULL,           /* null 字面量 */
    AST_EX_CLASS_LIT,      /* T.class / int.class：载荷 u.class_lit.binary_name */
    AST_EX_CHAR,           /* char 字面量：复用 int_value，值为 UTF-16 单元 */
    AST_EX_ARRAY_INIT,     /* { a, b, ... } 数组初始化式 */
    AST_EX_SWITCH,         /* switch 表达式：u.switch_expr 指向合成 AST_ST_SWITCH */
    AST_EX_ASSIGN          /* 赋值表达式：lhs = rhs / lhs op= rhs（P1 解析） */
} AstExprKind;

typedef struct AstExpr AstExpr;
typedef struct AstStmt AstStmt;
struct AstExpr {
    AstExprKind kind;
    int line;
    int col;
    AstTypeRef ty;        /* 语义分析填写；Parser 置 VOID（new 会先填类名） */
    union {
        int32_t int_value;
        int64_t long_value;
        float float_value;
        double double_value;
        char *string;       /* 已解码的字符串字面量 */
        struct {
            char *name;
            int is_field;   /* sema：0=局部，1=静态字段，2=实例字段（简单名） */
            char *owner;    /* 静态字段的声明类（sema 填写），可为接口 */
        } name;             /* AST_EX_NAME */
        struct { AstBinOp op; AstExpr *lhs, *rhs; } bin;
        struct {
            AstCmpOp op;
            AstExpr *lhs, *rhs;
            int is_ref;       /* sema：1=引用比较（==/!=），0=数值比较 */
        } cmp;
        struct { AstLogicOp op; AstExpr *lhs, *rhs; } logic;
        struct { AstExpr *cond, *then_expr, *else_expr; } cond;
        struct { AstExpr *operand; int delta; int prefix; } incdec;
        AstExpr *operand;
        struct {
            char *owner;      /* 限定类名（静态调用），NULL 表示本类或接收者调用 */
            char *decl_owner; /* sema 解析出的声明类：invokevirtual 的目标类 */
            char *name;
            char *desc;       /* 方法描述符，sema 填写 */
            AstExpr *receiver; /* 显式接收者；NULL 表示无 */
            AstExpr **args;
            int arg_count;
            int invoke_kind;  /* AstCallKind，sema 填写 */
            int synthetic;    /* 1=sema 合成调用（拆箱等），重复 type_of 时直接沿用 */
            int owner_iface;  /* 1=owner 是接口：静态方法要用 InterfaceMethodref */
            int varargs_pack_from; /* >=0：从该下标起的实参打包为末参数组；-1=否 */
            AstTypeRef varargs_elem; /* pack 时的元素类型 */
            char *type_args; /* 显式方法类型实参，如 obj.<HK, HV>opsForHash() */
        } call;
        struct {
            AstTypeRef elem_type;
            AstExpr *size;
            AstExpr *size2; /* 矩形第二维；锯齿 new T[m][] / new T[m][][] 对应维为 NULL */
            AstExpr *size3; /* 矩形第三维；不足三维或该维锯齿为 NULL */
            AstExpr *init;  /* 数组初始化式 { ... }（new T[] { ... }） */
            int dims;       /* 结果数组维度：1..3（含锯齿） */
        } new_array;
        struct {
            char *cls;        /* 被实例化的类 */
            const char *type_args; /* P2.4：new Foo<...>() 的泛型实参源码文本 */
            char *desc;       /* 构造器描述符，sema 按实参选定后填写 */
            AstExpr **args;
            int arg_count;
            int varargs_pack_from; /* >=0：从该下标起打包为 varargs 数组 */
            AstTypeRef varargs_elem;
            AstExpr *qualifier;    /* outer.new Inner() 的外层表达式；NULL=无 */
            int is_anonymous;      /* 1=new X(...) { ... } */
            char *anon_name;       /* 匿名类解析期名字（如 $anon1），用于绑定到生成的类 */
            char *anon_base;       /* 匿名类表达式的静态类型（被继承类/接口） */
        } new_object;
        struct { AstExpr *array; AstExpr *index; } at;
        struct { AstExpr *operand; char *type_name; char *pattern_name; char *type_args; } typeop; /* INSTANCEOF / CAST / 模式绑定 */
        struct { char *binary_name; } class_lit; /* AST_EX_CLASS_LIT */
        struct { AstExpr **items; int count; } array_init; /* AST_EX_ARRAY_INIT */
        struct { AstStmt *stmt; } switch_expr; /* AST_EX_SWITCH */
        struct {
            AstExpr *lhs, *rhs;
            int compound;   /* 0='='；1=复合赋值，op 给出对应二元运算 */
            AstBinOp op;
            AstTypeRef compound_type; /* 复合运算提升后的类型（sema 填写） */
        } assign;           /* AST_EX_ASSIGN */
        struct {
            AstExpr *object;
            char *name;
            char *decl_owner; /* sema 解析出的字段声明类 */
            char *desc;       /* 外部字段擦除描述符；本地字段为 NULL */
            int is_static;    /* 1=Type.NAME 形式的静态字段访问 */
            int via_instance; /* 1=实例限定的静态字段访问，需先求值接收者 */
        } field;              /* AST_EX_FIELD */
        struct {
            char **param_names;   /* lambda 形参名 */
            AstTypeRef *param_types; /* 显式类型；未写时为 AST_TY_VOID，由目标类型推断 */
            int param_count;
            int explicit_params;  /* 1=源码显式写出形参类型，0=由目标类型推断 */
            AstStmt *body_items;  /* lambda 体语句（表达式体已改写成 return） */
            int body_count;
            AstTypeRef iface;     /* 目标函数式接口（sema 填写） */
            char *sam_name;       /* 唯一抽象方法名（sema 填写） */
            char *sam_desc;       /* 擦除后的 SAM 描述符（JVM 接口实现） */
            char *inst_desc;      /* 捕获实参特化后的实例方法描述符 */
            AstTypeRef ret_type;  /* 语义返回类型（lower 生成 lambda 方法） */
            AstTypeRef inferred_ret; /* 从 return 表达式收集的实际返回类型 */
            int has_inferred_ret;
            int expr_body;        /* 1=表达式体 lambda（值兼容或 void 兼容） */
            char **cap_names;     /* 捕获的局部变量名；"this" 表示外围实例 */
            AstTypeRef *cap_types;
            int cap_count;
            int cap_cap;
            char *impl_name;      /* lower 生成的合成方法名 */
            int impl_owner_iface; /* 1=合成方法属于接口（InterfaceMethodref） */
        } lambda;
        struct {
            int is_type;          /* 1=Type::m，0=expr::m */
            char *type_name;      /* is_type 时的源码类型名 */
            AstExpr *receiver;    /* 非类型限定时的接收者表达式 */
            char *name;           /* 方法名；构造器引用为 "new" */
            int is_ctor;
            AstTypeRef iface;     /* 目标函数式接口 */
            char *sam_name;
            char *sam_desc;
            char *inst_desc;
            AstTypeRef sam_ret;
            AstTypeRef impl_ret;  /* 实现方法的语义返回类型，用于 R 反向推断 */
            char *impl_owner;     /* 目标方法声明类（sema 填写） */
            char *impl_name;      /* 目标方法名（构造器为 <init>） */
            char *impl_desc;
            int ref_kind;         /* JVMS MethodHandle reference_kind */
            int impl_owner_iface; /* 1=声明方法是接口（InterfaceMethodref） */
        } method_ref;
        char *iface_super;    /* AST_EX_IFACE_SUPER：I.super 里的接口名 I */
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
    AST_ST_FIELD_STORE,    /* obj.field = expr */
    AST_ST_CTOR_CALL,      /* 显式构造器调用 super(...) / this(...)，必须是构造器首句 */
    AST_ST_SWITCH,
    AST_ST_BREAK,
    AST_ST_CONTINUE, /* continue [label] */
    AST_ST_DO,       /* do body while (cond);：then_block + expr */
    AST_ST_LABEL,    /* label: stmt：label + labeled_stmt */
    AST_ST_TRY,    /* try_block + catches + 可选 finally */
    AST_ST_THROW,  /* expr */
    AST_ST_SYNC,   /* synchronized (expr) block：expr + then_block */
    AST_ST_YIELD,  /* switch 表达式 arm 中的 yield expr; */
    AST_ST_FOREACH,/* 复杂表达式增强 for（P1 语法占位，旧数组脱糖路径不变） */
    AST_ST_LOCAL_CLASS /* 局部类型声明（P1 语法占位） */
} AstStmtKind;

typedef struct {
    AstStmt *items;
    int count;
} AstBlock;
typedef struct {
    char **type_names; /* catch 类型二进制名；multi-catch 时含多个备选 */
    int type_count;
    char *var_name;   /* 绑定变量 */
    AstBlock body;
    int line;
    int col;
} AstCatch;

typedef struct AstSwitchCase AstSwitchCase;
typedef struct {
    AstExpr *labels;     /* 保留旧字段式单标签访问（P1 多标签见 label_list） */
    AstExpr **label_list;/* case A, B -> / case A, B: 的全部标签 */
    int label_count;
    int arrow;           /* 1=case ... -> 形式 */
    int line;
    int col;
} AstSwitch;

struct AstSwitchCase {
    AstExpr *label;      /* case 标签常量表达式；default 为 NULL */
    AstExpr **labels;    /* 多标签 case：A, B */
    int label_count;
    int arrow;           /* 1=case ... -> 形式（body 为表达式语句/yield/块） */
    int32_t value;       /* sema 求值后的 int case 标签；default 不用 */
    int32_t *label_values; /* 多标签 case 逐个求值后的值（与 labels 平行） */
    int is_default;      /* 1=default 臂 */
    int is_pattern;      /* 1=类型模式 case T v */
    char *pat_type;      /* 类型模式/记录模式的类型名（源码点分名，names 解析成二进制名） */
    char *pat_name;      /* 类型模式绑定变量名（可空） */
    int is_record_pattern; /* 1=record 解构模式 T(comp...) */
    char **pat_comp_types; /* 记录模式组件类型名 */
    char **pat_comp_names; /* 记录模式组件绑定名 */
    int pat_comp_count;
    AstBlock body;       /* 该标签后的语句，直到下一个 case/default/} */
    int line;
    int col;
};

typedef struct {
    AstTypeRef type;
    char *var_name;
    AstExpr *init;
    int is_var_ref; /* Java 9 try (existingVar) 资源；init=NULL */
    int line;
    int col;
} AstResource;

struct AstStmt {
    AstStmtKind kind;
    int line;
    int col;
    int print_err;        /* AST_ST_PRINT：0=System.out，1=System.err */
    int print_no_newline; /* AST_ST_PRINT：1=print（不换行），0=println */
    int is_final;         /* AST_ST_DECL：final 局部变量 */
    int is_cleanup;       /* AST_ST_DECL：Lombok @Cleanup 局部变量 */
    AstTypeRef type;      /* DECL / ASSIGN / ARRAY_STORE 的声明或目标元素类型 */
    char *name;           /* DECL / ASSIGN / ARRAY_STORE 的目标名字 */
    char *field_owner;    /* 字段写入的目标类（sema 解析出的声明类） */
    char *field_desc;     /* 外部字段写入的擦除描述符；本地字段为 NULL */
    int name_is_field;    /* ASSIGN：0=局部，1=静态字段，2=实例字段（sema 填写） */
    int is_compound;      /* ASSIGN/FIELD_STORE/ARRAY_STORE：1=op= 复合赋值 */
    AstBinOp compound_op; /* is_compound 时的二元运算 */
    AstTypeRef compound_type; /* 数值提升后的运算结果类型（sema 填写） */
    AstExpr *expr;        /* 右值 / 条件 / return / print / call */
    AstExpr *index;       /* ARRAY_STORE 下标 */
    AstExpr *index2;      /* ARRAY_STORE：a[i][j]=v 的第二维；NULL 表示一维 */
    AstExpr *index3;      /* ARRAY_STORE：a[i][j][k]=v 的第三维；NULL 表示不足三维 */
    AstExpr *object;      /* FIELD_STORE 接收者 */
    /* AST_ST_CTOR_CALL：super(...) 或 this(...) */
    int is_super;         /* 1=super(...)，0=this(...) */
    AstExpr **args;       /* 构造器实参，所有权随 AST 统一释放 */
    int arg_count;
    char *ctor_owner;     /* sema 解析出的目标类 */
    char *ctor_desc;      /* sema 选定的构造器描述符 */
    int ctor_varargs_pack_from; /* >=0：构造器 varargs 松散调用打包起点 */
    AstTypeRef ctor_varargs_elem;
    AstBlock then_block;
    AstBlock else_block;
    /* AST_ST_FOR */
    AstStmt *for_init;    /* 可选，所有权在本节点 */
    AstExpr *for_cond;    /* 可选；NULL 表示恒真 */
    AstStmt *for_update;  /* 可选 */
    AstBlock for_body;
    /* AST_ST_SWITCH */
    AstSwitchCase *cases;
    int case_count;
    /* AST_ST_TRY */
    AstBlock try_block;
    AstCatch *catches;
    int catch_count;
    AstBlock finally_block; /* has_finally 时有效 */
    int has_finally;
    /* AST_ST_BREAK / AST_ST_CONTINUE / AST_ST_LABEL */
    char *label;            /* 目标或声明的标签名；无标签跳转为 NULL */
    char *local_class_name; /* AST_ST_LOCAL_CLASS：局部类型名（P1 语法占位） */
    int local_class_kind;   /* 1=class, 2=interface, 3=enum, 4=record, 5=@interface */
    AstStmt *labeled_stmt;  /* AST_ST_LABEL：被标签修饰的语句，所有权在本节点 */
    /* AST_ST_TRY：try-with-resources 资源列表（可空） */
    AstResource *resources;
    int resource_count;
};

typedef struct AstParam AstParam;
typedef struct AstAnno AstAnno;
typedef struct AstAnnoValue AstAnnoValue;
typedef struct { char *name; AstAnnoValue *value; } AstAnnoElem;
struct AstAnnoValue {
    int kind; /* 0=RAW 表达式（待 sema 求值）, 1=INT,2=LONG,3=BOOL,4=CHAR,5=BYTE,
                 6=SHORT,7=FLOAT,8=DOUBLE,9=STRING,10=CLASS,11=ENUM,12=ANNO,13=ARRAY */
    AstExpr *expr;   /* RAW：源码表达式 AST */
    char *str;       /* STRING 词法值；CLASS 二进制名；ENUM owner */
    char *name;      /* ENUM 常量名 */
    long long i;
    double d;
    int tag;         /* 数值/布尔/字符的 AstType 标签 */
    AstAnno *anno;
    AstAnnoValue **items;
    int item_count;
};
struct AstAnno {
    char *type_name; /* 注解类型原始点分名，如 Deprecated / a.b.C */
    AstAnnoElem *elems;
    int elem_count;
    int line;
    int col;
    int visibility; /* sema: 1 visible, 0 invisible, -1 omit */
    int type_use;
    int decl_use;
    /* P2：TYPE_USE 注解在类型内的位置（JVM type_path 字节串，每步一对
       (type_path_kind, type_argument_index)）；type_path_set=0 表示声明位置注解，
       由 sema/lower 按空路径处理。 */
    int type_path_set;
    unsigned char type_path[24];
    int type_path_len;
};
struct AstParam {
    char *name;
    AstTypeRef type;
    char *annotations; /* P1：参数注解源码摘要（可空） */
    AstAnno **anno_list;
    int anno_count;
};
typedef struct AstClass AstClass;

typedef struct {
    char *name;
    int line;
    int col;
    AstTypeRef return_type;
    AstParam *params;
    int param_count;
    int is_static;        /* 1=static 方法，0=实例方法 */
    int is_ctor;          /* 1=构造器：名字存为 "<init>"、返回 void */
    int is_abstract;      /* 1=抽象方法：没有方法体（接口方法默认如此） */
    int is_native;        /* 1=native 方法：没有方法体，实现由 VM 的原生注册表提供 */
    int is_default;       /* 1=接口 default 方法：有方法体，可被类继承 */
    int is_varargs;       /* 1=末参为 Type...（类型已是对应数组） */
    int is_synchronized;  /* 1=方法 ACC_SYNCHRONIZED */
    int access;           /* AstAccess */
    /* throws 子句：names 为规范化后的二进制名数组，由 names 趟填充 */
    char **throws_names;
    int throws_count;
    char *type_params;    /* P1：方法/构造器泛型类型参数源码摘要（可空） */
    const char *generic_sig;    /* P2.4：JVM 方法 Signature（可空） */
    char *annotations;    /* P1：方法注解源码摘要（可空） */
    AstAnno **anno_list;
    int anno_count;
    AstAnnoValue *default_value; /* @interface 元素默认值（可空） */
    int is_compact_ctor;  /* record 紧凑构造器 */
    int is_bridge;        /* P2.4：编译器合成的桥方法 */
    int suppress_checked_throws; /* Lombok @SneakyThrows：跳过本方法的受检异常检查 */
    /* 外部泛型方法的擦除描述符（sema 驻留字符串）；代码生成必须用它实现接口。 */
    const char *erased_desc;
    AstBlock body;
} AstMethod;

typedef struct {
    char *name;
    int line;
    int col;
    AstTypeRef type;
    int is_static;        /* 1=static 字段，0=实例字段 */
    int is_final;         /* 1=final 字段（class 文件写 ACC_FINAL，sema 查一次赋值） */
    int is_enum_constant; /* 1=枚举常量字段（ACC_ENUM 且 static final） */
    int access;           /* AstAccess */
    char *annotations;    /* P1：字段注解源码摘要（可空） */
    AstAnno **anno_list;
    int anno_count;
    AstExpr *init;        /* 可选初始化表达式 */
} AstField;

/* 一个顶层类型声明：类或接口。一个编译单元可以有多个（javac 的
   CompilationUnit 语义），其中最多一个 public。 */
typedef struct {
    AstBlock block;
    int before_field;     /* 源码位置：此前已声明的字段数，用于保持初始化顺序 */
    int line;
    int col;
} AstInitBlock;

struct AstClass {
    char *name;           /* 二进制名（本工程没有包，等同于简单名） */
    const char *src_name; /* 声明所在源文件（模块批编译时用于诊断定位，借用） */
    char *super_name;     /* class 的 extends；NULL 表示 java/lang/Object */
    char *super_args;     /* P2.4：extends 的泛型实参源码（可空） */
    char **ifaces;        /* class 的 implements / interface 的 extends 列表 */
    char **iface_args;    /* P2.4：与 ifaces 对齐的泛型实参（元素可空） */
    int iface_count;
    char **permit_names;  /* sealed permits 列表 */
    int permit_count;
    char *type_params;    /* 泛型类型参数源码摘要（可空） */
    const char *generic_sig;    /* P2.4：JVM 类 Signature（可空） */
    char *annotations;    /* 类型注解源码摘要（可空） */
    AstAnno **anno_list;
    int anno_count;
    int is_public;
    int nested_public;    /* 1=嵌套类型在 JVM class access_flags 中应写 ACC_PUBLIC */
    int is_final;         /* 1=final class（record 恒为 final） */
    int is_interface;     /* 1=interface 声明 */
    int is_abstract;      /* 1=abstract class 声明（接口本身天然抽象） */
    int is_enum;          /* 1=enum：自包含 final 风格类，非 java.lang.Enum */
    int is_record;        /* 1=record 声明 */
    int is_annotation;    /* 1=@interface 声明 */
    int is_sealed;        /* 1=sealed 声明 */
    int is_nested;        /* 1=成员嵌套类型 */
    int is_local;         /* 1=局部类型 */
    int is_anonymous;     /* 1=匿名类 */
    int has_outer_this;   /* 匿名类在实例上下文创建：携带 this$0 外层实例 */
    int is_static_nested; /* 1=static 成员类型（不携带外层实例） */
    char *outer_name;     /* 外层类二进制名（成员/局部类型） */
    char *enclosing_method; /* 匿名/局部类所在外层方法名（可空） */
    char *enclosing_desc;   /* enclosing_method 的方法描述符（可空） */
    char **capture_names; /* 局部类捕获的词法局部变量名（与构造器前置参数平行） */
    int capture_count;
    int line;
    int col;
    AstField *fields;
    int field_count;
    AstInitBlock *static_blocks;
    int static_block_count;
    AstInitBlock *instance_blocks;
    int instance_block_count;
    AstMethod *methods;
    int method_count;
    AstParam *record_params; /* record 组件：类型 + 名字 */
    int record_param_count;
    AstClass *nested;     /* 成员/局部/匿名嵌套类型（P1 语法树保存） */
    int nested_count;
};

/* import 声明（JLS 7.5）：保留源码写法（点分名）。
   is_wildcard=0：单类型导入 a.b.C；is_wildcard=1：按需导入 a.b.*。 */
typedef struct {
    char *name;          /* 点分名：a.b.C 或 a.b（不含末尾 .* ） */
    int is_wildcard;
    int is_static;       /* P1：import static（成员/按需静态导入） */
    int line;
    int col;
} AstImport;

typedef struct {
    const char *src_name;
    char *pkg;            /* 包名（二进制形式 a/b）；NULL 表示默认包 */
    AstImport *imports;
    int import_count;
    AstClass *classes;
    int class_count;
    /* sema 驻留的外部类名/泛型 Signature；lower 仍会读取，随 AST 一起释放。 */
    char **sema_strings;
    int sema_string_count;
    int sema_string_cap;
    int names_resolved;   /* 1=名称解析已完成（模块批编译合并多单元后跳过二次解析） */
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
