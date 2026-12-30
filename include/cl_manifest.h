#ifndef CL_MANIFEST_H
#define CL_MANIFEST_H

/* 可执行 jar 的 META-INF/MANIFEST.MF 主段属性对象。
   通过 cl_manifest_create 创建，调用 self->read(self, jar_path) 读取，
   使用 self->destroy(self) 或 cl_manifest_destroy 释放。
   字段为 malloc 字符串或 NULL。成功返回 0，读取/解析失败返回 -1。 */
typedef struct ClManifest {
    char *main_class;
    char *start_class;
    char *spring_boot_classes;
    char *spring_boot_lib;
    char *spring_boot_version;

    int (*read)(struct ClManifest *self, const char *jar_path);
    void (*free)(struct ClManifest *self);
    void (*destroy)(struct ClManifest *self);
} ClManifest;

ClManifest *cl_manifest_create(void);
void cl_manifest_destroy(ClManifest *m);

#endif