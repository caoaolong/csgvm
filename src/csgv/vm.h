#ifndef CSGV_VM_H
#define CSGV_VM_H

#include "classfile.h"

enum
{
    CSGV_SLOT_INT = 0,
    CSGV_SLOT_REF = 1,
    CSGV_SLOT_LONG = 2,
};

typedef struct csgv_slot_t
{
    uint8_t kind;
    union
    {
        int32_t i;
        uint32_t ref;
        int64_t l;
    } data;
} csgv_slot_t;

typedef struct csgv_vm_t
{
    const csgv_classfile_binary_t *binary;
    csgv_method_info_t *main_method;

    /* 执行状态 */
    uint32_t pc;
    csgv_slot_t *locals;
    uint32_t locals_count;
    csgv_slot_t *stack;
    uint32_t stack_size;
    uint32_t sp;

    /* 解析常量池中的 Class 条目，返回类名（失败返回 NULL） */
    const char *(*resolve_class)(struct csgv_vm_t *self, uint16_t index);

    int (*run)(struct csgv_vm_t *self);
} csgv_vm_t;

csgv_vm_t *csgv_vm_create(const csgv_classfile_binary_t *entry_binary,
                          csgv_method_info_t *main_method);
void csgv_vm_destroy(csgv_vm_t *self);

#endif
