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

#endif
