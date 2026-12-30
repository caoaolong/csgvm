#ifndef CLASSPATH_H
#define CLASSPATH_H

#include <stddef.h>
#include <stdint.h>

/* 编译期 classpath 读取器：目录、.jar/.zip 与 JDK 17 .jmod 统一按二进制类名查找。
   与运行时 loader（只读目录、面向 csgv）分开，避免影响教学 JVM 的加载语义。 */

/* 读取 binary_name（如 java/util/List）对应的 class 字节；调用方 free(*out)。
   成功返回 0，未找到或损坏返回 -1。 */
int cp_read_class(const char *classpath, const char *binary_name,
                  uint8_t **out, size_t *out_len);

/* 是否存在指定类 / 包（包覆盖目录与归档条目）。存在返回 1，否则 0。 */
int cp_has_class(const char *classpath, const char *binary_name);
int cp_has_package(const char *classpath, const char *binary_name);

/* 读取任意 classpath 资源（目录或 jar 条目），调用方 free(*out)。 */
int cp_read_resource(const char *classpath, const char *name,
                     uint8_t **out, size_t *out_len);

/* 读取所有 classpath 根（目录、普通 jar、Boot fat jar 的 BOOT-INF/classes 与嵌套 jar）
   中同名的资源；每个缓冲区以 '\0' 结尾。调用方逐项 free(outs[i]) 再 free(outs)/free(lens)。 */
int cp_read_resources(const char *classpath, const char *name,
                      uint8_t ***outs, size_t **lens, int *out_count);

/* 枚举所有 jar 中 name 以 prefix 开头且以 suffix 结尾的条目，调用方释放每一项与数组。 */
int cp_list_archive_resources(const char *classpath, const char *prefix,
                              const char *suffix, char ***out, int *out_count);

/* 返回 classpath 中存在指定资源的所有 root 下标（按 classpath 顺序），
   供运行时 ClassLoader.getResources 为每个命中生成一个 URL；调用方 free(*out_roots)。 */
int cp_find_resource_roots(const char *classpath, const char *name,
                           int **out_roots, int *out_count);

/* 从指定 root（cp_find_resource_roots 返回的下标）读取资源；调用方 free(*out)。 */
int cp_read_resource_by_root(const char *classpath, int root_index, const char *name,
                             uint8_t **out, size_t *out_len);

/* 返回指定资源的全部命中（同一 classpath 根内，例如 Boot fat jar 的多个嵌套 jar，
   会有多个同名资源）。每个命中由 root 下标 + root 内同名序号 occurrence 组成，
   顺序与 classpath / Boot 资源索引顺序一致。调用方 free(*out_roots)/free(*out_occurrences)。 */
int cp_find_resource_hits(const char *classpath, const char *name,
                          int **out_roots, int **out_occurrences, int *out_count);

/* 按 root 下标和 root 内 occurrence 读取资源；调用方 free(*out)。 */
int cp_read_resource_by_hit(const char *classpath, int root_index, int occurrence,
                            const char *name, uint8_t **out, size_t *out_len);

/* 枚举 Spring Boot fat jar 中 BOOT-INF/classes 下的应用类（返回无 .class 的二进制类名），
   用于 csgv 的控制器扫描；普通 jar/目录不返回。调用方逐项与数组释放。 */
int cp_list_boot_app_classes(const char *classpath, char ***out, int *out_count);

/* 释放内部索引缓存（进程退出或切换 classpath 时自动重建）。 */
void cp_cache_clear(void);

#endif