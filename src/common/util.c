#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void buf_init(Buffer *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_reserve(Buffer *b, size_t need) {
    if (b->cap - b->len >= need) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap - b->len < need) cap *= 2;
    uint8_t *p = realloc(b->data, cap);
    if (!p) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    b->data = p;
    b->cap = cap;
}

static void buf_put(Buffer *b, uint8_t v) {
    buf_reserve(b, 1);
    b->data[b->len++] = v;
}

void buf_u1(Buffer *b, uint8_t v) { buf_put(b, v); }

void buf_u2(Buffer *b, uint16_t v) {
    buf_put(b, (uint8_t)(v >> 8));
    buf_put(b, (uint8_t)v);
}

void buf_patch_u2(Buffer *b, size_t pos, uint16_t v) {
    if (pos + 2 > b->len) return;
    b->data[pos] = (uint8_t)(v >> 8);
    b->data[pos + 1] = (uint8_t)v;
}

void buf_u4(Buffer *b, uint32_t v) {
    buf_put(b, (uint8_t)(v >> 24));
    buf_put(b, (uint8_t)(v >> 16));
    buf_put(b, (uint8_t)(v >> 8));
    buf_put(b, (uint8_t)v);
}

void buf_patch_u4(Buffer *b, size_t pos, uint32_t v) {
    if (pos + 4 > b->len) return;
    b->data[pos] = (uint8_t)(v >> 24);
    b->data[pos + 1] = (uint8_t)(v >> 16);
    b->data[pos + 2] = (uint8_t)(v >> 8);
    b->data[pos + 3] = (uint8_t)v;
}

void buf_bytes(Buffer *b, const uint8_t *p, size_t n) {
    buf_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

void buf_utf8(Buffer *b, const char *s) {
    size_t n = strlen(s);
    if (n > 65535) {
        fprintf(stderr, "utf8 constant too long\n");
        exit(1);
    }
    buf_u2(b, (uint16_t)n);
    buf_bytes(b, (const uint8_t *)s, n);
}

void buf_free(Buffer *b) {
    free(b->data);
    buf_init(b);
}

uint8_t *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *p = malloc((size_t)n + 1);
    if (!p) {
        fclose(f);
        return NULL;
    }
    if (fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return NULL;
    }
    p[n] = 0;
    fclose(f);
    if (out_len) *out_len = (size_t)n;
    return p;
}

int write_file(const char *path, const uint8_t *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        return -1;
    }
    size_t written = fwrite(data, 1, len, f);
    int rc = fclose(f);
    if (written != len || rc != 0) {
        fprintf(stderr, "failed to write %s\n", path);
        return -1;
    }
    return 0;
}

uint16_t rd_u2(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

uint32_t rd_u4(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int csg_dotted_to_binary(const char *dotted, char *out, size_t out_cap) {
    if (!dotted || !out || out_cap == 0) return -1;
    size_t w = 0;
    for (const char *p = dotted; *p; p++) {
        if (w + 1 >= out_cap) return -1;
        out[w++] = (*p == '.') ? '/' : *p;
    }
    out[w] = 0;
    return 0;
}

int csg_binary_to_dotted(const char *binary, char *out, size_t out_cap) {
    if (!binary || !out || out_cap == 0) return -1;
    size_t w = 0;
    for (const char *p = binary; *p; p++) {
        if (w + 1 >= out_cap) return -1;
        out[w++] = (*p == '/') ? '.' : *p;
    }
    out[w] = 0;
    return 0;
}

int csg_entry_try_as_path(const char *entry) {
    if (!entry || !entry[0]) return 0;
    size_t n = strlen(entry);
    if (n > 6 && strcmp(entry + n - 6, ".class") == 0) return 1;
    return strchr(entry, '/') != NULL || strchr(entry, '\\') != NULL;
}

int csg_entry_is_plain_name(const char *entry) {
    return entry && entry[0] && !strchr(entry, '/') && !strchr(entry, '\\');
}
