#define _POSIX_C_SOURCE 200809L

#include "jar_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

/* 从 MANIFEST.MF 解析主类和启动类 */
static void csgv_jar_env_parse_manifest(const char *manifest, size_t manifest_size,
                                        char *main_class, size_t main_class_size,
                                        char *start_class, size_t start_class_size)
{
    const char *line = manifest;
    const char *end = manifest + manifest_size;

    if (main_class_size > 0)
    {
        main_class[0] = '\0';
    }
    if (start_class_size > 0)
    {
        start_class[0] = '\0';
    }

    while (line < end)
    {
        const char *line_end = line;
        size_t line_len;
        char *out = NULL;
        size_t out_size = 0;
        size_t key_len = 0;

        while (line_end < end && *line_end != '\n')
        {
            line_end++;
        }
        line_len = (size_t)(line_end - line);
        if (line_len > 0 && line[line_len - 1] == '\r')
        {
            line_len--;
        }

        if (line_len > 11 && strncmp(line, "Main-Class:", 11) == 0)
        {
            out = main_class;
            out_size = main_class_size;
            key_len = 11;
        }
        else if (line_len > 12 && strncmp(line, "Start-Class:", 12) == 0)
        {
            out = start_class;
            out_size = start_class_size;
            key_len = 12;
        }

        if (out && out_size > 0)
        {
            const char *value = line + key_len;
            const char *value_end = line + line_len;
            size_t value_len;

            while (value < value_end && (*value == ' ' || *value == '\t'))
            {
                value++;
            }
            while (value_end > value &&
                   (value_end[-1] == ' ' || value_end[-1] == '\t'))
            {
                value_end--;
            }
            value_len = (size_t)(value_end - value);
            if (value_len >= out_size)
            {
                value_len = out_size - 1;
            }
            memcpy(out, value, value_len);
            out[value_len] = '\0';
        }

        if (line_end == end)
        {
            break;
        }
        line = line_end + 1;
    }
}

/* 打开 jar 文件为 zip */
static int csgv_jar_env_set_main_class(csgv_jar_file_t *self,
                                       const char *main_class,
                                       const char *start_class)
{
    const char *entry = NULL;
    char *copy;

    if (start_class[0] &&
        (!main_class[0] ||
         strstr(main_class, "org.springframework.boot.loader") != NULL))
    {
        entry = start_class;
    }
    else if (main_class[0])
    {
        entry = main_class;
    }
    if (!entry)
    {
        return -1;
    }

    copy = strdup(entry);
    if (!copy)
    {
        return -1;
    }

    free(self->main_class);
    self->main_class = copy;
    return 0;
}

/* 在 BOOT-INF/lib 下的嵌套 jar 中查找类字节码 */
static void *csgv_jar_file_extract_from_libs(csgv_jar_file_t *self,
                                             const char *path, size_t *size)
{
    mz_uint count;

    if (!self || !self->zip || !path)
    {
        return NULL;
    }

    count = mz_zip_reader_get_num_files(self->zip);
    for (mz_uint i = 0; i < count; i++)
    {
        mz_zip_archive_file_stat stat;
        mz_zip_archive inner;
        void *lib;
        size_t lib_size = 0;
        size_t name_len;
        void *bytecode;

        if (!mz_zip_reader_file_stat(self->zip, i, &stat) ||
            stat.m_is_directory)
        {
            continue;
        }
        if (strncmp(stat.m_filename, "BOOT-INF/lib/", 13) != 0)
        {
            continue;
        }
        name_len = strlen(stat.m_filename);
        if (name_len <= 4 ||
            strcmp(stat.m_filename + name_len - 4, ".jar") != 0)
        {
            continue;
        }

        lib = mz_zip_reader_extract_to_heap(self->zip, i, &lib_size, 0);
        if (!lib)
        {
            continue;
        }
        memset(&inner, 0, sizeof(inner));
        if (mz_zip_reader_init_mem(&inner, lib, lib_size, 0))
        {
            bytecode = mz_zip_reader_extract_file_to_heap(&inner, path, size,
                                                          0);
            mz_zip_reader_end(&inner);
            mz_free(lib);
            if (bytecode)
            {
                return bytecode;
            }
            continue;
        }
        mz_free(lib);
    }
    return NULL;
}

static csgv_classfile_t *csgv_jar_file_create_classfile(csgv_jar_file_t *self,
                                                       const char *fullname)
{
    csgv_classfile_t *classfile;
    const char *prefix = "BOOT-INF/classes/";
    const char *suffix = ".class";
    size_t fullname_len;
    size_t prefix_len = strlen(prefix);
    size_t suffix_len = strlen(suffix);
    size_t path_len;
    char *path;
    void *bytecode;
    size_t bytecode_size = 0;

    if (!self || !self->zip || !fullname || !fullname[0])
    {
        return NULL;
    }

    fullname_len = strlen(fullname);
    path_len = prefix_len + fullname_len + suffix_len + 1;
    path = (char *)malloc(path_len);
    if (!path)
    {
        return NULL;
    }

    memcpy(path, prefix, prefix_len);
    for (size_t i = 0; i < fullname_len; i++)
    {
        path[prefix_len + i] = fullname[i] == '.' ? '/' : fullname[i];
    }
    memcpy(path + prefix_len + fullname_len, suffix, suffix_len + 1);

    bytecode = mz_zip_reader_extract_file_to_heap(
        self->zip, path, &bytecode_size, 0);
    if (!bytecode)
    {
        /* 类不在 BOOT-INF/classes 里时，再到 BOOT-INF/lib 的 jar 里找 */
        bytecode = csgv_jar_file_extract_from_libs(
            self, path + prefix_len, &bytecode_size);
    }
    free(path);
    if (!bytecode)
    {
        return NULL;
    }

    classfile = csgv_classfile_create(fullname, (unsigned char *)bytecode,
                                      bytecode_size);
    if (!classfile)
    {
        mz_free(bytecode);
        return NULL;
    }
    return classfile;
}

static int csgv_jar_env_prepare(csgv_jar_file_t *self)
{
    void *manifest;
    size_t manifest_size = 0;
    char main_class[512];
    char start_class[512];

    if (!self || !self->zip)
    {
        return -1;
    }

    /* 读取 manifest */
    manifest = mz_zip_reader_extract_file_to_heap(
        self->zip, "META-INF/MANIFEST.MF", &manifest_size, 0);

    if (!manifest)
    {
        return -1;
    }

    /* 解析 manifest */
    csgv_jar_env_parse_manifest((const char *)manifest, manifest_size,
                                main_class, sizeof(main_class),
                                start_class, sizeof(start_class));

    /* 设置主类 */
    if (csgv_jar_env_set_main_class(self, main_class, start_class) != 0)
    {
        mz_free(manifest);
        return -1;
    }

    fwrite(manifest, 1, manifest_size, stdout);
    mz_free(manifest);
    return 0;
}

csgv_jar_file_t *csgv_jar_env_create(const char *jar_path)
{
    csgv_jar_file_t *self;

    if (!jar_path)
    {
        return NULL;
    }

    self = (csgv_jar_file_t *)calloc(1, sizeof(*self));
    if (!self)
    {
        return NULL;
    }

    self->zip = (mz_zip_archive *)calloc(1, sizeof(*self->zip));
    if (!self->zip)
    {
        free(self);
        return NULL;
    }

    if (!mz_zip_reader_init_file(self->zip, jar_path, 0))
    {
        free(self->zip);
        free(self);
        return NULL;
    }

    self->main_class = NULL;
    self->prepare = csgv_jar_env_prepare;
    self->create_classfile = csgv_jar_file_create_classfile;

    return self;
}

void csgv_jar_env_destroy(csgv_jar_file_t *self)
{
    if (!self)
    {
        return;
    }
    if (self->zip)
    {
        mz_zip_reader_end(self->zip);
        free(self->zip);
    }
    free(self->main_class);
    free(self);
}
