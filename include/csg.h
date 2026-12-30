#ifndef CSG_H
#define CSG_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buffer;

void buf_init(Buffer *b);
void buf_reserve(Buffer *b, size_t need);
void buf_u1(Buffer *b, uint8_t v);
void buf_u2(Buffer *b, uint16_t v);
void buf_patch_u2(Buffer *b, size_t pos, uint16_t v);
void buf_u4(Buffer *b, uint32_t v);
void buf_patch_u4(Buffer *b, size_t pos, uint32_t v);
void buf_bytes(Buffer *b, const uint8_t *p, size_t n);
void buf_utf8(Buffer *b, const char *s);
void buf_free(Buffer *b);

uint8_t *read_file(const char *path, size_t *out_len);
int write_file(const char *path, const uint8_t *data, size_t len);

uint16_t rd_u2(const uint8_t *p);
uint32_t rd_u4(const uint8_t *p);

/* 类名格式互转：点分名 a.b.C ↔ JVM 二进制名 a/b/C。
   成功返回 0；参数非法或 out_cap 不足返回 -1（失败时不清空 out）。 */
int csg_dotted_to_binary(const char *dotted, char *out, size_t out_cap);
int csg_binary_to_dotted(const char *binary, char *out, size_t out_cap);

/* 启动入口格式判断：含 '/'、'\' 或以 .class 结尾时优先按文件路径加载。 */
int csg_entry_try_as_path(const char *entry);
/* 入口是否为非空、且不含路径分隔符的普通类名（可能是点分名或二进制名）。 */
int csg_entry_is_plain_name(const char *entry);

#endif
