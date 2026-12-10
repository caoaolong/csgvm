#ifndef STACKMAP_H
#define STACKMAP_H

#include "ir.h"
#include <stdint.h>

/* 常量池只读视图 + 按需确保 Class 项（写出 Object 验证类型时需要） */
typedef struct SmtCp SmtCp;
struct SmtCp {
    void *userdata;
    const char *this_class; /* 本类二进制名，TY_OBJECT / new 用 */
    uint8_t (*get_tag)(SmtCp *cp, uint16_t index);
    uint16_t (*get_a)(SmtCp *cp, uint16_t index);
    uint16_t (*get_b)(SmtCp *cp, uint16_t index);
    const char *(*get_utf8)(SmtCp *cp, uint16_t index);
    uint16_t (*ensure_class)(SmtCp *cp, const char *binary_name);
};

/* 根据字节码计算 StackMapTable 属性体（含 number_of_entries，不含 name/length）。
   无跳转目标时 *out_len=0 且 *out_attr=NULL，表示可不写该属性。
   失败返回 -1。成功时 *out_attr 由 malloc 分配，调用方 free。 */
int smt_build(const uint8_t *code, uint32_t code_len,
              uint16_t max_stack, uint16_t max_locals,
              const IrType *entry_locals, int entry_local_count,
              const uint16_t *handler_pcs, int handler_count,
              SmtCp *cp,
              uint8_t **out_attr, uint32_t *out_len);

#endif
