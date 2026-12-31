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
void csgv_classfile_binary_destroy(csgv_classfile_binary_t *binary);

#endif
