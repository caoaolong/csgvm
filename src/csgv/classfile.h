#ifndef CSGV_CLASSFILE_H
#define CSGV_CLASSFILE_H

#include <stddef.h>

typedef struct csgv_classfile_t
{
    char *full_name;
    unsigned char *bytecode;
    size_t bytecode_size;
} csgv_classfile_t;

#endif
