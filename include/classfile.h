#ifndef CLASSFILE_H
#define CLASSFILE_H

#include "csg.h"
#include "ir.h"

#define ACC_PUBLIC 0x0001u
#define ACC_STATIC 0x0008u
#define ACC_SUPER  0x0020u

typedef struct {
    uint8_t tag;
    union {
        struct { uint16_t name_index; } class_ref;
        struct { uint8_t *bytes; uint16_t len; } utf8;
        struct { uint16_t class_index, name_and_type_index; } ref;
        struct { uint16_t name_index, desc_index; } nat;
        struct { uint16_t hi, lo; } integer;
    } u;
} CpEntry;

typedef struct {
    uint16_t access_flags;
    uint16_t name_index;
    uint16_t desc_index;
    uint16_t max_stack;
    uint16_t max_locals;
    uint8_t *code;
    uint32_t code_len;
} MethodInfo;

typedef struct {
    uint16_t access_flags;
    uint16_t name_index;
    uint16_t desc_index;
} FieldInfo;

typedef struct {
    uint16_t minor;
    uint16_t major;
    uint16_t cp_count;
    CpEntry *cp;
    uint16_t access_flags;
    uint16_t this_class;
    uint16_t super_class;
    uint16_t fields_count;
    FieldInfo *fields;
    uint16_t methods_count;
    MethodInfo *methods;
} ClassFile;

int cf_write_program(const IrProgram *program, Buffer *out);
int cf_read(const uint8_t *data, size_t len, ClassFile *out);
void cf_free(ClassFile *cf);
const char *cf_utf8(const ClassFile *cf, uint16_t index);
/* this_class 的二进制名；失败返回 NULL */
const char *cf_class_name(const ClassFile *cf);
/* Methodref/Fieldref 的拥有者类二进制名 */
const char *cf_ref_class_name(const ClassFile *cf, uint16_t index);
const MethodInfo *cf_find_method(const ClassFile *cf, const char *name, const char *desc);
const MethodInfo *cf_find_method_named(const ClassFile *cf, const char *name);

#endif
