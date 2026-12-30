#ifndef CLASSFILE_H
#define CLASSFILE_H

#include "csg.h"
#include "ir.h"

#define ACC_PUBLIC    0x0001u
#define ACC_PRIVATE   0x0002u
#define ACC_PROTECTED 0x0004u
#define ACC_STATIC    0x0008u
#define ACC_ENUM      0x4000u
#define ACC_FINAL     0x0010u
#define ACC_SUPER         0x0020u /* 类：ACC_SUPER；方法同值位为 ACC_SYNCHRONIZED */
#define ACC_SYNCHRONIZED  0x0020u
#define ACC_BRIDGE        0x0040u /* 方法：编译器生成的桥方法（泛型擦除等） */
#define ACC_VARARGS       0x0080u /* 方法：可变参数（末参为数组） */
#define ACC_NATIVE    0x0100u /* 方法：实现不在 class 文件里，由 VM 的原生注册表提供 */
#define ACC_INTERFACE 0x0200u
#define ACC_ANNOTATION 0x2000u
#define ACC_ABSTRACT  0x0400u

typedef struct {
    uint8_t tag;
    union {
        struct { uint16_t name_index; } class_ref;   /* 7/8/16/19/20 */
        struct { uint8_t *bytes; uint16_t len; } utf8; /* 1 */
        /* 9/10/11 是 class+name_and_type；17/18 的两个 u2 分别是
           bootstrap_method_attr_index 与 name_and_type_index */
        struct { uint16_t class_index, name_and_type_index; } ref;
        struct { uint16_t name_index, desc_index; } nat;
        struct { uint16_t hi, lo; } integer;
        struct { uint32_t hi, lo; } lval; /* CONSTANT_Long(5)：高/低 32 位 */
        struct { uint8_t ref_kind; uint16_t ref_index; } handle; /* 15 */
    } u;
} CpEntry;

typedef struct {
    uint16_t start_pc, end_pc, handler_pc, catch_type; /* catch_type=0 表示 finally/任意 */
} ExceptionEntry;

typedef struct {
    uint16_t access_flags;
    uint16_t name_index;
    uint16_t desc_index;
    uint16_t max_stack;
    uint16_t max_locals;
    uint8_t *code;
    uint32_t code_len;
    ExceptionEntry *exceptions;
    uint16_t exception_count;
    uint16_t signature_index; /* 可选 Signature 属性（泛型签名）；0=无 */
    uint16_t *throws_types;   /* Exceptions 属性：CONSTANT_Class 下标数组 */
    uint16_t throws_count;
    uint16_t mp_count;        /* MethodParameters 属性条目数 */
    uint16_t *mp_name_indices;/* MethodParameters 名称下标（可 0） */
    uint8_t *mp_flags;        /* MethodParameters flags（FINAL/SYNTHETIC/MANDATED） */
    /* CSIT 即时编译元数据：csit_meta 为单块 malloc，由 cf_free 直接释放 */
    uint32_t csit_hits;
    int8_t csit_state;        /* 0=未编译, 1=已编译, -1=不编译 */
    /* 零帧微方法分类缓存：0=未判定 -1=非平凡 1=return void 2=return null
       3..9=iconst_-1..5+ireturn 10=实例字段 getter 11=实例字段 setter（slot 见 trivial_slot） */
    int8_t trivial_kind;
    int32_t trivial_slot;
    void *csit_meta;
    /* Code 属性内嵌 StackMapTable 的原始属性体（含 number_of_entries）；无则 NULL。
       VM 用它做 StackMapTable 驱动的方法级类型检查，cf_free 释放。 */
    uint8_t *stackmap;
    uint32_t stackmap_len;
    int8_t verify_state;      /* 0=未检查 1=StackMapTable 类型检查通过 -1=回退动态检查 */
} MethodInfo;

typedef struct {
    uint16_t access_flags;
    uint16_t name_index;
    uint16_t desc_index;
    uint16_t constantvalue_index; /* ConstantValue 属性的 CP 下标；0=无 */
    uint16_t signature_index;     /* 可选 Signature 属性（泛型签名）；0=无 */
} FieldInfo;

/* 类级 BootstrapMethods 属性的一条：引导方法句柄 + 静态参数 */
typedef struct {
    uint16_t method_ref;  /* CONSTANT_MethodHandle 下标 */
    uint16_t arg_count;
    uint16_t *args;       /* 每个元素是常量池下标 */
} BootstrapMethod;

int cf_write_program(const IrProgram *program, Buffer *out);
/* 全局开关：写 class 时为方法附加 MethodParameters 属性（-parameters）。 */
void cf_set_emit_parameters(int on);
/* 类级注解元数据（供语义分析读取外部注解类的 @Retention / @Repeatable） */
typedef struct {
    int retention;          /* -2=无 @Retention, -1=SOURCE, 0=CLASS, 1=RUNTIME */
    char repeatable[256];   /* @Repeatable 容器类名（点分二进制名）；空=无 */
} CfAnnoMeta;

/* ClassFile 对象定义及方法（class_file.h），放在支持类型之后避免循环依赖。 */
#include "class_file.h"

#endif
