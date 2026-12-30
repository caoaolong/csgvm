#ifndef CLASS_LOADER_H
#define CLASS_LOADER_H

#include "loaded_class.h"
#include <stddef.h>

/* 类加载器对象。
   通过 class_loader_create / class_loader_create_with_bootstrap 创建，
   使用 self->load / self->find / self->load_file / self->define_synthetic 加载类，
   使用 self->destroy 或 class_loader_destroy 释放（会连带释放 parent）。 */
typedef struct ClassLoader
{
    char **roots;
    int root_count;
    char *classpath; /* 原始类路径串，用于目录扫描未命中时回退读取 jar/zip/jmod */
    LoadedClass **classes;
    int class_count;
    int class_cap;
    struct ClassLoader *parent; /* App → Bootstrap；Bootstrap 为 NULL */
    int is_bootstrap;
    /* 类名 → LoadedClass 开放寻址哈希，替代 cl_find 的 O(n) 线性扫描。
       key 直接指向 LoadedClass.name，生命周期与 classes 一致。 */
    struct ClNameEntry *name_hash;
    int name_hash_cap;
    /* 负向查找缓存（已确认不存在的类名），避免 @ConditionalOnClass 等重复触发跨库探测。 */
    char **miss_hash;
    int miss_count;
    int miss_cap;

    /* OOP 方法 */
    LoadedClass *(*load)(struct ClassLoader *self, const char *binary_name);
    LoadedClass *(*load_file)(struct ClassLoader *self, const char *path);
    LoadedClass *(*find)(struct ClassLoader *self, const char *binary_name);
    LoadedClass *(*find_any)(struct ClassLoader *self, const char *binary_name);
    /* 运行时合成类（lambda 代理）：ClassFile 所有权转移给 LoadedClass。 */
    LoadedClass *(*define_synthetic)(struct ClassLoader *self, ClassFile *cf, const char *name);
    void (*free)(struct ClassLoader *self);
    void (*destroy)(struct ClassLoader *self);
} ClassLoader;

ClassLoader *class_loader_create(const char *classpath);
ClassLoader *class_loader_create_with_bootstrap(const char *classpath, const char *bootstrap_path);
void class_loader_destroy(ClassLoader *cl);

#endif