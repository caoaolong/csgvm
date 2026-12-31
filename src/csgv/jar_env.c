#define _POSIX_C_SOURCE 200809L

#include "jar_env.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
static int csgv_jar_env_set_main_class(csgv_jar_env_t *self,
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

static int csgv_jar_env_open_zip(csgv_jar_env_t *self,
                                 mz_zip_archive *zip,
                                 FILE **file_out)
{
    off_t archive_size;
    int dup_fd;
    FILE *file;

    *file_out = NULL;
    if (!self || self->fd < 0)
    {
        return -1;
    }

    archive_size = lseek(self->fd, 0, SEEK_END);
    if (archive_size < 0 || lseek(self->fd, 0, SEEK_SET) < 0)
    {
        return -1;
    }

    dup_fd = dup(self->fd);
    if (dup_fd < 0)
    {
        return -1;
    }
    file = fdopen(dup_fd, "rb");
    if (!file)
    {
        close(dup_fd);
        return -1;
    }

    memset(zip, 0, sizeof(*zip));
    if (!mz_zip_reader_init_cfile(zip, file, (mz_uint64)archive_size, 0))
    {
        fclose(file);
        return -1;
    }

    *file_out = file;
    return 0;
}

static int csgv_jar_env_prepare(csgv_jar_env_t *self)
{
    mz_zip_archive zip;
    FILE *file = NULL;
    void *manifest;
    size_t manifest_size = 0;
    char main_class[512];
    char start_class[512];

    /* 以 zip 方式打开 jar 文件 */
    if (csgv_jar_env_open_zip(self, &zip, &file) != 0)
    {
        return -1;
    }

    /* 读取 manifest */
    manifest = mz_zip_reader_extract_file_to_heap(
        &zip, "META-INF/MANIFEST.MF", &manifest_size, 0);
    mz_zip_reader_end(&zip);
    fclose(file);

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

csgv_jar_env_t *csgv_jar_env_create(const char *jar_path)
{
    csgv_jar_env_t *self;
    int flags = O_RDONLY;

#ifdef O_BINARY
    flags |= O_BINARY;
#endif

    if (!jar_path)
    {
        return NULL;
    }

    self = (csgv_jar_env_t *)calloc(1, sizeof(*self));
    if (!self)
    {
        return NULL;
    }

    self->fd = -1;
    self->main_class = NULL;
    self->prepare = csgv_jar_env_prepare;

    self->fd = open(jar_path, flags);
    if (self->fd < 0)
    {
        free(self);
        return NULL;
    }

    return self;
}

void csgv_jar_env_destroy(csgv_jar_env_t *self)
{
    if (!self)
    {
        return;
    }
    if (self->fd >= 0)
    {
        close(self->fd);
    }
    free(self->main_class);
    free(self);
}
