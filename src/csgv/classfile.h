#ifndef CSGV_CLASSFILE_H
#define CSGV_CLASSFILE_H

#include <stddef.h>
#include <stdint.h>

enum
{
    CSGV_CP_UTF8 = 1,
    CSGV_CP_INTEGER = 3,
    CSGV_CP_FLOAT = 4,
    CSGV_CP_LONG = 5,
    CSGV_CP_DOUBLE = 6,
    CSGV_CP_CLASS = 7,
    CSGV_CP_STRING = 8,
    CSGV_CP_FIELDREF = 9,
    CSGV_CP_METHODREF = 10,
    CSGV_CP_INTERFACE_METHODREF = 11,
    CSGV_CP_NAME_AND_TYPE = 12,
    CSGV_CP_METHOD_HANDLE = 15,
    CSGV_CP_METHOD_TYPE = 16,
    CSGV_CP_DYNAMIC = 17,
    CSGV_CP_INVOKE_DYNAMIC = 18,
    CSGV_CP_MODULE = 19,
    CSGV_CP_PACKAGE = 20,
};

typedef struct csgv_cp_info_t
{
    uint8_t tag;
    union
    {
        struct
        {
            uint16_t length;
            char *bytes;
        } utf8;
        uint32_t integer;
        uint32_t float_bits;
        uint64_t long_bits;
        uint64_t double_bits;
        uint16_t class_name_index;
        uint16_t string_index;
        struct
        {
            uint16_t class_index;
            uint16_t name_and_type_index;
        } ref;
        struct
        {
            uint16_t name_index;
            uint16_t descriptor_index;
        } name_and_type;
        struct
        {
            uint8_t reference_kind;
            uint16_t reference_index;
        } method_handle;
        uint16_t method_type_index;
        struct
        {
            uint16_t bootstrap_method_attr_index;
            uint16_t name_and_type_index;
        } dynamic_info;
        uint16_t module_index;
        uint16_t package_index;
    } data;
} csgv_cp_info_t;

enum
{
    CSGV_ACC_PUBLIC = 0x0001,
    CSGV_ACC_STATIC = 0x0008,
};

typedef struct csgv_attribute_info_t
{
    uint16_t name_index;
    uint32_t length;
    const unsigned char *info;
} csgv_attribute_info_t;

typedef struct csgv_exception_handler_t
{
    uint16_t start_pc;
    uint16_t end_pc;
    uint16_t handler_pc;
    uint16_t catch_type;
} csgv_exception_handler_t;

typedef struct csgv_code_info_t
{
    uint16_t max_stack;
    uint16_t max_locals;
    uint32_t code_length;
    const unsigned char *code;
    uint16_t exception_table_length;
    csgv_exception_handler_t *exception_table;
    uint16_t attributes_count;
    csgv_attribute_info_t *attributes;
} csgv_code_info_t;

typedef struct csgv_field_info_t
{
    uint16_t access_flags;
    uint16_t name_index;
    uint16_t descriptor_index;
    uint16_t attributes_count;
    csgv_attribute_info_t *attributes;
} csgv_field_info_t;

typedef struct csgv_method_info_t
{
    uint16_t access_flags;
    uint16_t name_index;
    uint16_t descriptor_index;
    uint16_t attributes_count;
    csgv_attribute_info_t *attributes;
    csgv_code_info_t *code;
} csgv_method_info_t;

typedef struct csgv_classfile_binary_t
{
    uint32_t magic;
    uint16_t minor_version;
    uint16_t major_version;
    uint16_t constant_pool_count;
    csgv_cp_info_t *constant_pool;
    uint16_t access_flags;
    uint16_t this_class;
    uint16_t super_class;
    uint16_t interfaces_count;
    uint16_t *interfaces;
    uint16_t fields_count;
    csgv_field_info_t *fields;
    uint16_t methods_count;
    csgv_method_info_t *methods;
    uint16_t attributes_count;
    csgv_attribute_info_t *attributes;
} csgv_classfile_binary_t;

typedef struct csgv_classfile_t
{
    char *full_name;
    unsigned char *bytecode;
    size_t bytecode_size;
    csgv_classfile_binary_t *(*parse)(struct csgv_classfile_t *self);
} csgv_classfile_t;

csgv_classfile_t *csgv_classfile_create(const char *full_name,
                                        unsigned char *bytecode,
                                        size_t bytecode_size);
const char *csgv_classfile_binary_utf8(const csgv_classfile_binary_t *binary,
                                      uint16_t index);
const char *csgv_classfile_binary_class_name(
    const csgv_classfile_binary_t *binary, uint16_t class_index);
csgv_method_info_t *csgv_classfile_binary_find_main(
    const csgv_classfile_binary_t *binary);
void csgv_classfile_binary_destroy(csgv_classfile_binary_t *binary);

#endif
