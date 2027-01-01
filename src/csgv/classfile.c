#define _POSIX_C_SOURCE 200809L

#include "classfile.h"

#include <stdlib.h>
#include <string.h>

typedef struct csgv_reader_t
{
    const unsigned char *data;
    size_t size;
    size_t pos;
} csgv_reader_t;

static const char *csgv_binary_utf8(const csgv_classfile_binary_t *binary,
                                    uint16_t index);
static const char *csgv_binary_class_name(
    const csgv_classfile_binary_t *binary, uint16_t class_index);

static int csgv_reader_u1(csgv_reader_t *reader, uint8_t *out)
{
    if (reader->pos >= reader->size)
    {
        return -1;
    }
    *out = reader->data[reader->pos++];
    return 0;
}

static int csgv_reader_bytes(csgv_reader_t *reader, size_t count,
                             const unsigned char **out)
{
    if (reader->pos > reader->size ||
        count > reader->size - reader->pos)
    {
        return -1;
    }
    *out = reader->data + reader->pos;
    reader->pos += count;
    return 0;
}

static int csgv_reader_u2(csgv_reader_t *reader, uint16_t *out)
{
    const unsigned char *p;

    if (csgv_reader_bytes(reader, 2, &p) != 0)
    {
        return -1;
    }
    *out = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
    return 0;
}

static int csgv_reader_u4(csgv_reader_t *reader, uint32_t *out)
{
    const unsigned char *p;

    if (csgv_reader_bytes(reader, 4, &p) != 0)
    {
        return -1;
    }
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
    return 0;
}

static int csgv_reader_u8(csgv_reader_t *reader, uint64_t *out)
{
    const unsigned char *p;
    uint64_t value = 0;

    if (csgv_reader_bytes(reader, 8, &p) != 0)
    {
        return -1;
    }
    for (size_t i = 0; i < 8; i++)
    {
        value = (value << 8) | p[i];
    }
    *out = value;
    return 0;
}

static void csgv_cp_cleanup(csgv_cp_info_t *constant_pool,
                            uint16_t constant_pool_count)
{
    if (!constant_pool)
    {
        return;
    }
    for (uint16_t i = 1; i < constant_pool_count; i++)
    {
        if (constant_pool[i].tag == CSGV_CP_UTF8)
        {
            free(constant_pool[i].data.utf8.bytes);
        }
    }
    free(constant_pool);
}

void csgv_classfile_binary_destroy(csgv_classfile_binary_t *binary)
{
    if (!binary)
    {
        return;
    }
    csgv_cp_cleanup(binary->constant_pool, binary->constant_pool_count);
    free(binary->interfaces);
    if (binary->fields)
    {
        for (uint16_t i = 0; i < binary->fields_count; i++)
        {
            free(binary->fields[i].attributes);
        }
        free(binary->fields);
    }
    if (binary->methods)
    {
        for (uint16_t i = 0; i < binary->methods_count; i++)
        {
            csgv_code_info_t *code = binary->methods[i].code;

            if (code)
            {
                free(code->exception_table);
                free(code->attributes);
                free(code);
            }
            free(binary->methods[i].attributes);
        }
        free(binary->methods);
    }
    free(binary->attributes);
    free(binary);
}

static int csgv_cp_parse(csgv_reader_t *reader, csgv_cp_info_t *cp)
{
    uint8_t tag;

    if (csgv_reader_u1(reader, &tag) != 0)
    {
        return -1;
    }
    cp->tag = tag;

    switch (tag)
    {
    case CSGV_CP_UTF8:
    {
        uint16_t length;
        const unsigned char *bytes;
        char *text;

        if (csgv_reader_u2(reader, &length) != 0 ||
            csgv_reader_bytes(reader, length, &bytes) != 0)
        {
            return -1;
        }
        text = (char *)malloc((size_t)length + 1);
        if (!text)
        {
            return -1;
        }
        memcpy(text, bytes, length);
        text[length] = '\0';
        cp->data.utf8.length = length;
        cp->data.utf8.bytes = text;
        return 0;
    }
    case CSGV_CP_INTEGER:
        return csgv_reader_u4(reader, &cp->data.integer);
    case CSGV_CP_FLOAT:
        return csgv_reader_u4(reader, &cp->data.float_bits);
    case CSGV_CP_LONG:
        return csgv_reader_u8(reader, &cp->data.long_bits);
    case CSGV_CP_DOUBLE:
        return csgv_reader_u8(reader, &cp->data.double_bits);
    case CSGV_CP_CLASS:
        return csgv_reader_u2(reader, &cp->data.class_name_index);
    case CSGV_CP_STRING:
        return csgv_reader_u2(reader, &cp->data.string_index);
    case CSGV_CP_FIELDREF:
    case CSGV_CP_METHODREF:
    case CSGV_CP_INTERFACE_METHODREF:
        if (csgv_reader_u2(reader, &cp->data.ref.class_index) != 0)
        {
            return -1;
        }
        return csgv_reader_u2(reader, &cp->data.ref.name_and_type_index);
    case CSGV_CP_NAME_AND_TYPE:
        if (csgv_reader_u2(reader, &cp->data.name_and_type.name_index) != 0)
        {
            return -1;
        }
        return csgv_reader_u2(reader,
                              &cp->data.name_and_type.descriptor_index);
    case CSGV_CP_METHOD_HANDLE:
        if (csgv_reader_u1(reader,
                           &cp->data.method_handle.reference_kind) != 0)
        {
            return -1;
        }
        return csgv_reader_u2(reader,
                              &cp->data.method_handle.reference_index);
    case CSGV_CP_METHOD_TYPE:
        return csgv_reader_u2(reader, &cp->data.method_type_index);
    case CSGV_CP_DYNAMIC:
    case CSGV_CP_INVOKE_DYNAMIC:
        if (csgv_reader_u2(reader,
                           &cp->data.dynamic_info.bootstrap_method_attr_index) != 0)
        {
            return -1;
        }
        return csgv_reader_u2(reader,
                              &cp->data.dynamic_info.name_and_type_index);
    case CSGV_CP_MODULE:
        return csgv_reader_u2(reader, &cp->data.module_index);
    case CSGV_CP_PACKAGE:
        return csgv_reader_u2(reader, &cp->data.package_index);
    default:
        return -1;
    }
}

static int csgv_attributes_parse(csgv_reader_t *reader, uint16_t *count,
                                 csgv_attribute_info_t **attributes)
{
    uint16_t n;
    csgv_attribute_info_t *list;

    *count = 0;
    *attributes = NULL;

    if (csgv_reader_u2(reader, &n) != 0)
    {
        return -1;
    }
    if (n == 0)
    {
        return 0;
    }

    list = (csgv_attribute_info_t *)calloc(n, sizeof(*list));
    if (!list)
    {
        return -1;
    }

    for (uint16_t i = 0; i < n; i++)
    {
        const unsigned char *info;

        if (csgv_reader_u2(reader, &list[i].name_index) != 0 ||
            csgv_reader_u4(reader, &list[i].length) != 0 ||
            csgv_reader_bytes(reader, list[i].length, &info) != 0)
        {
            free(list);
            return -1;
        }
        list[i].info = info;
    }

    *count = n;
    *attributes = list;
    return 0;
}

static int csgv_member_parse(csgv_reader_t *reader,
                             uint16_t *access_flags,
                             uint16_t *name_index,
                             uint16_t *descriptor_index,
                             uint16_t *attributes_count,
                             csgv_attribute_info_t **attributes)
{
    if (csgv_reader_u2(reader, access_flags) != 0 ||
        csgv_reader_u2(reader, name_index) != 0 ||
        csgv_reader_u2(reader, descriptor_index) != 0)
    {
        return -1;
    }
    return csgv_attributes_parse(reader, attributes_count, attributes);
}

static csgv_code_info_t *csgv_code_parse(const csgv_attribute_info_t *attribute)
{
    csgv_code_info_t *code;
    csgv_reader_t reader;

    if (!attribute)
    {
        return NULL;
    }

    reader.data = attribute->info;
    reader.size = attribute->length;
    reader.pos = 0;

    code = (csgv_code_info_t *)calloc(1, sizeof(*code));
    if (!code)
    {
        return NULL;
    }

    if (csgv_reader_u2(&reader, &code->max_stack) != 0 ||
        csgv_reader_u2(&reader, &code->max_locals) != 0 ||
        csgv_reader_u4(&reader, &code->code_length) != 0 ||
        csgv_reader_bytes(&reader, code->code_length, &code->code) != 0 ||
        csgv_reader_u2(&reader, &code->exception_table_length) != 0)
    {
        goto fail;
    }

    if (code->exception_table_length > 0)
    {
        code->exception_table = (csgv_exception_handler_t *)calloc(
            code->exception_table_length, sizeof(*code->exception_table));
        if (!code->exception_table)
        {
            goto fail;
        }
        for (uint16_t i = 0; i < code->exception_table_length; i++)
        {
            csgv_exception_handler_t *handler = &code->exception_table[i];

            if (csgv_reader_u2(&reader, &handler->start_pc) != 0 ||
                csgv_reader_u2(&reader, &handler->end_pc) != 0 ||
                csgv_reader_u2(&reader, &handler->handler_pc) != 0 ||
                csgv_reader_u2(&reader, &handler->catch_type) != 0)
            {
                goto fail;
            }
        }
    }

    if (csgv_attributes_parse(&reader, &code->attributes_count,
                              &code->attributes) != 0)
    {
        goto fail;
    }

    return code;

fail:
    free(code->exception_table);
    free(code->attributes);
    free(code);
    return NULL;
}

static csgv_classfile_binary_t *csgv_classfile_parse(csgv_classfile_t *self)
{
    csgv_classfile_binary_t *binary;
    csgv_reader_t reader;

    if (!self || !self->bytecode || self->bytecode_size < 10)
    {
        return NULL;
    }

    reader.data = self->bytecode;
    reader.size = self->bytecode_size;
    reader.pos = 0;

    binary = (csgv_classfile_binary_t *)calloc(1, sizeof(*binary));
    if (!binary)
    {
        return NULL;
    }

    if (csgv_reader_u4(&reader, &binary->magic) != 0 ||
        csgv_reader_u2(&reader, &binary->minor_version) != 0 ||
        csgv_reader_u2(&reader, &binary->major_version) != 0 ||
        csgv_reader_u2(&reader, &binary->constant_pool_count) != 0)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }

    if (binary->magic != 0xCAFEBABE || binary->constant_pool_count == 0)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }

    binary->constant_pool = (csgv_cp_info_t *)calloc(
        binary->constant_pool_count, sizeof(*binary->constant_pool));
    if (!binary->constant_pool)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }

    for (uint16_t i = 1; i < binary->constant_pool_count; i++)
    {
        csgv_cp_info_t *cp = &binary->constant_pool[i];

        if (csgv_cp_parse(&reader, cp) != 0)
        {
            csgv_classfile_binary_destroy(binary);
            return NULL;
        }
        if (cp->tag == CSGV_CP_LONG || cp->tag == CSGV_CP_DOUBLE)
        {
            if (i + 1 >= binary->constant_pool_count)
            {
                csgv_classfile_binary_destroy(binary);
                return NULL;
            }
            i++;
        }
    }

    if (csgv_reader_u2(&reader, &binary->access_flags) != 0 ||
        csgv_reader_u2(&reader, &binary->this_class) != 0 ||
        csgv_reader_u2(&reader, &binary->super_class) != 0 ||
        csgv_reader_u2(&reader, &binary->interfaces_count) != 0)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }

    if (binary->interfaces_count > 0)
    {
        binary->interfaces = (uint16_t *)calloc(
            binary->interfaces_count, sizeof(*binary->interfaces));
        if (!binary->interfaces)
        {
            csgv_classfile_binary_destroy(binary);
            return NULL;
        }
        for (uint16_t i = 0; i < binary->interfaces_count; i++)
        {
            if (csgv_reader_u2(&reader, &binary->interfaces[i]) != 0)
            {
                csgv_classfile_binary_destroy(binary);
                return NULL;
            }
        }
    }

    if (csgv_reader_u2(&reader, &binary->fields_count) != 0)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }
    if (binary->fields_count > 0)
    {
        binary->fields = (csgv_field_info_t *)calloc(
            binary->fields_count, sizeof(*binary->fields));
        if (!binary->fields)
        {
            csgv_classfile_binary_destroy(binary);
            return NULL;
        }
        for (uint16_t i = 0; i < binary->fields_count; i++)
        {
            csgv_field_info_t *field = &binary->fields[i];

            if (csgv_member_parse(&reader, &field->access_flags,
                                  &field->name_index,
                                  &field->descriptor_index,
                                  &field->attributes_count,
                                  &field->attributes) != 0)
            {
                csgv_classfile_binary_destroy(binary);
                return NULL;
            }
        }
    }

    if (csgv_reader_u2(&reader, &binary->methods_count) != 0)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }
    if (binary->methods_count > 0)
    {
        binary->methods = (csgv_method_info_t *)calloc(
            binary->methods_count, sizeof(*binary->methods));
        if (!binary->methods)
        {
            csgv_classfile_binary_destroy(binary);
            return NULL;
        }
        for (uint16_t i = 0; i < binary->methods_count; i++)
        {
            csgv_method_info_t *method = &binary->methods[i];

            if (csgv_member_parse(&reader, &method->access_flags,
                                  &method->name_index,
                                  &method->descriptor_index,
                                  &method->attributes_count,
                                  &method->attributes) != 0)
            {
                csgv_classfile_binary_destroy(binary);
                return NULL;
            }
        }

        for (uint16_t i = 0; i < binary->methods_count; i++)
        {
            csgv_method_info_t *method = &binary->methods[i];

            for (uint16_t j = 0; j < method->attributes_count; j++)
            {
                const char *name = csgv_binary_utf8(
                    binary, method->attributes[j].name_index);

                if (name && strcmp(name, "Code") == 0)
                {
                    method->code = csgv_code_parse(&method->attributes[j]);
                    if (!method->code)
                    {
                        csgv_classfile_binary_destroy(binary);
                        return NULL;
                    }
                    break;
                }
            }
        }
    }

    if (csgv_attributes_parse(&reader, &binary->attributes_count,
                              &binary->attributes) != 0)
    {
        csgv_classfile_binary_destroy(binary);
        return NULL;
    }

    /* 解析结果挂到 classfile 对象上，后续通过方法访问 */
    csgv_classfile_binary_destroy(self->binary);
    self->binary = binary;
    return binary;
}

static const char *csgv_binary_utf8(const csgv_classfile_binary_t *binary,
                                    uint16_t index)
{
    const csgv_cp_info_t *cp;

    if (!binary || !binary->constant_pool ||
        index == 0 || index >= binary->constant_pool_count)
    {
        return NULL;
    }
    cp = &binary->constant_pool[index];
    if (cp->tag != CSGV_CP_UTF8)
    {
        return NULL;
    }
    return cp->data.utf8.bytes;
}

static const char *csgv_binary_class_name(
    const csgv_classfile_binary_t *binary, uint16_t class_index)
{
    const csgv_cp_info_t *cp;

    if (!binary || !binary->constant_pool ||
        class_index == 0 || class_index >= binary->constant_pool_count)
    {
        return NULL;
    }
    cp = &binary->constant_pool[class_index];
    if (cp->tag != CSGV_CP_CLASS)
    {
        return NULL;
    }
    return csgv_binary_utf8(binary, cp->data.class_name_index);
}

static const char *csgv_classfile_utf8(csgv_classfile_t *self, uint16_t index)
{
    if (!self)
    {
        return NULL;
    }
    return csgv_binary_utf8(self->binary, index);
}

static const char *csgv_classfile_class_name(csgv_classfile_t *self,
                                             uint16_t class_index)
{
    if (!self)
    {
        return NULL;
    }
    return csgv_binary_class_name(self->binary, class_index);
}

static csgv_method_info_t *csgv_classfile_find_main(
    csgv_classfile_binary_t *entry_binary)
{
    csgv_classfile_binary_t *binary = entry_binary;

    if (!binary || !binary->methods)
    {
        return NULL;
    }

    for (uint16_t i = 0; i < binary->methods_count; i++)
    {
        csgv_method_info_t *method = &binary->methods[i];
        const char *name;
        const char *descriptor;

        if ((method->access_flags & CSGV_ACC_STATIC) == 0)
        {
            continue;
        }
        name = csgv_binary_utf8(binary, method->name_index);
        descriptor = csgv_binary_utf8(binary, method->descriptor_index);
        if (name && descriptor &&
            strcmp(name, "main") == 0 &&
            strcmp(descriptor, "([Ljava/lang/String;)V") == 0)
        {
            return method;
        }
    }
    return NULL;
}

csgv_classfile_t *csgv_classfile_create(const char *full_name,
                                        unsigned char *bytecode,
                                        size_t bytecode_size)
{
    csgv_classfile_t *classfile;

    if (!full_name || !bytecode)
    {
        return NULL;
    }

    classfile = (csgv_classfile_t *)calloc(1, sizeof(*classfile));
    if (!classfile)
    {
        return NULL;
    }

    classfile->full_name = strdup(full_name);
    if (!classfile->full_name)
    {
        free(classfile);
        return NULL;
    }

    classfile->bytecode = bytecode;
    classfile->bytecode_size = bytecode_size;
    classfile->parse = csgv_classfile_parse;
    classfile->main = csgv_classfile_find_main;
    classfile->utf8 = csgv_classfile_utf8;
    classfile->class_name = csgv_classfile_class_name;
    return classfile;
}
