#ifndef CSGV_VM_H
#define CSGV_VM_H

#include "classfile.h"
#include "jar_file.h"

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

typedef struct csgv_class_object_t
{
    const char *name;
} csgv_class_object_t;

typedef struct csgv_method_ref_t
{
    const char *owner;
    const char *name;
    const char *descriptor;
} csgv_method_ref_t;

typedef struct csgv_loaded_class_t
{
    char *name;
    csgv_classfile_t *classfile;
    csgv_classfile_binary_t *binary;
} csgv_loaded_class_t;

/* 调用栈中保存的调用方栈帧 */
typedef struct csgv_frame_t
{
    csgv_classfile_t *classfile;
    csgv_method_info_t *method;
    uint32_t pc;
    uint32_t sp;
    csgv_slot_t *locals;
    uint32_t locals_count;
    csgv_slot_t *stack;
    uint32_t stack_size;
} csgv_frame_t;

typedef struct csgv_vm_t
{
    csgv_classfile_t *classfile;
    csgv_method_info_t *main_method;
    csgv_method_info_t *method;
    csgv_jar_file_t *jar;

    /* 执行状态 */
    uint32_t pc;
    csgv_slot_t *locals;
    uint32_t locals_count;
    csgv_slot_t *stack;
    uint32_t stack_size;
    uint32_t sp;

    /* 调用栈 */
    csgv_frame_t *frames;
    uint32_t frame_count;
    uint32_t frame_capacity;

    /* 类对象表 */
    csgv_class_object_t *classes;
    uint32_t class_count;
    uint32_t class_capacity;

    /* 已加载的类缓存 */
    csgv_loaded_class_t *loaded_classes;
    uint32_t loaded_count;
    uint32_t loaded_capacity;

    /* 解析常量池中的 Class 条目，返回类名（失败返回 NULL） */
    const char *(*resolve_class)(struct csgv_vm_t *self, uint16_t index);
    /* 按类名查找或创建类对象，返回引用句柄（失败返回 0） */
    uint32_t (*resolve_class_object)(struct csgv_vm_t *self,
                                     const char *name);
    /* 解析常量池中的 Methodref / InterfaceMethodref（成功返回 0） */
    int (*resolve_method)(struct csgv_vm_t *self, uint16_t index,
                          csgv_method_ref_t *out);
    /* 按类名（内部形式 a/b/C）加载并解析目标类（失败返回 NULL） */
    csgv_classfile_t *(*load_class)(struct csgv_vm_t *self,
                                    const char *name);
    /* 在指定类中按方法名和描述符查找方法（失败返回 NULL） */
    const csgv_method_info_t *(*find_method)(
        struct csgv_vm_t *self, csgv_classfile_t *classfile,
        const char *name, const char *descriptor);

    int (*run)(struct csgv_vm_t *self);
} csgv_vm_t;

csgv_vm_t *csgv_vm_create(csgv_classfile_t *entry_classfile,
                          csgv_method_info_t *main_method,
                          csgv_jar_file_t *jar);
void csgv_vm_destroy(csgv_vm_t *self);

#endif
