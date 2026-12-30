#ifndef CLASS_FILE_H
#define CLASS_FILE_H

#include "classfile.h"
#include <stddef.h>
#include <stdint.h>

/* 已解析的 class 文件对象。
   通过 class_file_init() 初始化栈/内嵌对象，或 class_file_create() 创建堆对象；
   使用 cf.read(cf, data, len) 解析，使用 cf.free(cf) 释放内部字段。 */
typedef struct ClassFile
{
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

    /* OOP 方法 */
    int (*read)(struct ClassFile *self, const uint8_t *data, size_t len);
    void (*free)(struct ClassFile *self);
    void (*indexes_build)(struct ClassFile *self);
    const char *(*class_name)(const struct ClassFile *self);
    const char *(*ref_class_name)(const struct ClassFile *self, uint16_t index);
    const MethodInfo *(*find_method)(const struct ClassFile *self, const char *name,
                                     const char *desc);
    const MethodInfo *(*find_method_named)(const struct ClassFile *self, const char *name);
    int (*find_field_index)(const struct ClassFile *self, const char *name);
    const BootstrapMethod *(*bootstrap)(const struct ClassFile *self, uint16_t index);
    int (*method_handle)(const struct ClassFile *self, uint16_t index, uint8_t *ref_kind,
                         uint16_t *ref_index);
} ClassFile;

/* 清零字段并绑定对象方法（供栈上/内嵌 ClassFile 使用）。 */
void class_file_init(ClassFile *cf);
ClassFile *class_file_create(void);
void class_file_destroy(ClassFile *cf);

/* 常量池 UTF8 快路径：解释器/类加载高频调用，放头文件内联避免跨编译单元调用开销。 */
static inline const char *cf_utf8(const ClassFile *cf, uint16_t index) {
    if (!cf || !cf->cp || index == 0 || index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 1) return NULL;
    return (const char *)e->u.utf8.bytes;
}

/* 从 class 字节解析类级注解元数据；失败返回 -1 */
int cf_read_annotation_meta(const uint8_t *data, size_t len, CfAnnoMeta *out);

#endif