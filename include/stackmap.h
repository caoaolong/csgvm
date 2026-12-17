#ifndef STACKMAP_H
#define STACKMAP_H

#include "ir.h"
#include <stddef.h>
#include <stdint.h>

/* 常量池只读视图 + 按需确保 Class 项（写出 Object 验证类型时需要） */
typedef struct SmtCp SmtCp;
struct SmtCp {
    void *userdata;
    const char *this_class; /* 本类二进制名，TY_OBJECT / new 用 */
    const char *super_class; /* 直接父类二进制名；构造器校验 uninitializedThis 的 <init> 目标 */
    int is_constructor;      /* 当前方法是否为 <init>：入口 local0 用 uninitializedThis */
    uint8_t (*get_tag)(SmtCp *cp, uint16_t index);
    uint16_t (*get_a)(SmtCp *cp, uint16_t index);
    uint16_t (*get_b)(SmtCp *cp, uint16_t index);
    const char *(*get_utf8)(SmtCp *cp, uint16_t index);
    uint16_t (*ensure_class)(SmtCp *cp, const char *binary_name);
    /* 计算两个已初始化引用验证类型的公共类/接口名；无法精确计算时可写 java/lang/Object。
       返回 0 成功，-1 表示无层次信息，由合并器使用保守 Object。 */
    int (*common_reference)(SmtCp *cp, const char *left, const char *right,
                           char *out, size_t out_cap);
};

/* 异常表项：用于把受保护区间的局部变量状态合并进 handler 帧（synchronized/finally 需要）。
   catch_type 是常量池里 CONSTANT_Class 的下标；0 表示 catch-all（finally 用的 any handler）。 */
typedef struct {
    uint16_t start_pc;
    uint16_t end_pc;
    uint16_t handler_pc;
    uint16_t catch_type;
} SmtExcRange;

/* 根据字节码计算 StackMapTable 属性体（含 number_of_entries，不含 name/length）。
   无跳转目标时 *out_len=0 且 *out_attr=NULL，表示可不写该属性。
   失败返回 -1。成功时 *out_attr 由 malloc 分配，调用方 free。 */
/* entry_local_cls 可与 entry_locals 平行：OBJECT/REF_ARRAY* 的类或组件二进制名，可为 NULL */
int smt_build(const uint8_t *code, uint32_t code_len,
              uint16_t max_stack, uint16_t max_locals,
              const IrType *entry_locals, const char **entry_local_cls,
              int entry_local_count,
              const SmtExcRange *exc_ranges, int exc_count,
              SmtCp *cp,
              uint8_t **out_attr, uint32_t *out_len);

#endif
