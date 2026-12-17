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

/* 释放内部索引缓存（进程退出或切换 classpath 时自动重建）。 */
void cp_cache_clear(void);

#endif