#ifndef CSGV_JAR_ENV_H
#define CSGV_JAR_ENV_H

typedef struct csgv_jar_env_t
{
    int fd;
    char *main_class;
    int (*prepare)(struct csgv_jar_env_t *self);
} csgv_jar_env_t;

csgv_jar_env_t *csgv_jar_env_create(const char *jar_path);
void csgv_jar_env_destroy(csgv_jar_env_t *self);

#endif
