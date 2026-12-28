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

typedef struct {
    uint16_t minor;
    uint16_t major;
    uint16_t cp_count;
    CpEntry *cp;
    uint16_t access_flags;
    uint16_t this_class;
    uint16_t super_class;
    uint16_t interfaces_count;   /* 直接父接口个数 */
    uint16_t *interfaces;        /* 每项是 CONSTANT_Class 下标 */
    uint16_t fields_count;
    FieldInfo *fields;
    uint16_t methods_count;
    MethodInfo *methods;
    uint16_t signature_index; /* 类级 Signature 属性（泛型类声明）；0=无 */
    uint16_t bootstrap_count;
    BootstrapMethod *bootstraps;
    /* 运行时惰性/预建的名字哈希索引（CfIdx*），cf_free 释放；编译器侧可为 NULL。 */
    void *meth_idx;
    void *field_idx;
} ClassFile;

int cf_write_program(const IrProgram *program, Buffer *out);
/* 全局开关：写 class 时为方法附加 MethodParameters 属性（-parameters）。 */
void cf_set_emit_parameters(int on);
/* 类级注解元数据（供语义分析读取外部注解类的 @Retention / @Repeatable） */
typedef struct {
    int retention;          /* -2=无 @Retention, -1=SOURCE, 0=CLASS, 1=RUNTIME */
    char repeatable[256];   /* @Repeatable 容器类名（点分二进制名）；空=无 */
} CfAnnoMeta;

int cf_read(const uint8_t *data, size_t len, ClassFile *out);
/* 从 class 字节解析类级注解元数据；失败返回 -1 */
int cf_read_annotation_meta(const uint8_t *data, size_t len, CfAnnoMeta *out);
void cf_free(ClassFile *cf);
/* 常量池 UTF8 快路径：解释器/类加载高频调用，放头文件内联避免跨编译单元调用开销。 */
static inline const char *cf_utf8(const ClassFile *cf, uint16_t index) {
    if (!cf || !cf->cp || index == 0 || index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 1) return NULL;
    return (const char *)e->u.utf8.bytes;
}
/* this_class 的二进制名；失败返回 NULL */
const char *cf_class_name(const ClassFile *cf);
/* Methodref/Fieldref 的拥有者类二进制名 */
const char *cf_ref_class_name(const ClassFile *cf, uint16_t index);
const MethodInfo *cf_find_method(const ClassFile *cf, const char *name, const char *desc);
const MethodInfo *cf_find_method_named(const ClassFile *cf, const char *name);
/* 按字段名返回下标（哈希索引，未建索引时回退线性扫描）；找不到返回 -1。 */
int cf_find_field_index(const ClassFile *cf, const char *name);
/* cf_read 成功后预建方法/字段哈希索引（也可惰性调用）。 */
void cf_indexes_build(ClassFile *cf);
/* BootstrapMethods 属性项；越界或类未带该属性返回 NULL */
const BootstrapMethod *cf_bootstrap(const ClassFile *cf, uint16_t index);
/* CONSTANT_MethodHandle 的 reference_kind 与 reference_index */
int cf_method_handle(const ClassFile *cf, uint16_t index, uint8_t *ref_kind,
                     uint16_t *ref_index);

#endif
