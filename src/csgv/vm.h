#ifndef CSGV_VM_H
#define CSGV_VM_H

#include "classfile.h"

typedef struct csgv_vm_t
{
    const csgv_classfile_binary_t *binary;
    csgv_method_info_t *main_method;

    /* 执行状态 */
    uint32_t pc;
    int32_t *locals;
    uint32_t locals_count;
    int32_t *stack;
    uint32_t stack_size;
    uint32_t sp;

    int (*run)(struct csgv_vm_t *self);
} csgv_vm_t;

csgv_vm_t *csgv_vm_create(const csgv_classfile_binary_t *entry_binary,
                          csgv_method_info_t *main_method);
void csgv_vm_destroy(csgv_vm_t *self);

#endif
