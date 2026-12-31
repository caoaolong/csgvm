#ifndef CSGV_JAR_FILE_H
#define CSGV_JAR_FILE_H


#include "classfile.h"
#include "miniz.h"

typedef struct csgv_jar_file_t
{
    mz_zip_archive *zip;
    char *main_class;
    int (*prepare)(struct csgv_jar_file_t *self);
    csgv_classfile_t *(*create_classfile)(struct csgv_jar_file_t *self,
                                          const char *fullname);
} csgv_jar_file_t;

csgv_jar_file_t *csgv_jar_env_create(const char *jar_path);
void csgv_jar_env_destroy(csgv_jar_file_t *self);

#endif
