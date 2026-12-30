#include "cl_manifest.h"
#include "classpath.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int mf_char_eq_ci(char a, char b)
{
    if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
    return a == b;
}

static int mf_key_eq(const char *k, size_t n, const char *lit)
{
    size_t m = strlen(lit);
    if (n != m)
        return 0;
    for (size_t i = 0; i < m; i++)
    {
        if (!mf_char_eq_ci(k[i], lit[i]))
            return 0;
    }
    return 1;
}

static void mf_set(char **dst, const char *v, size_t n)
{
    char *p = malloc(n + 1);
    if (!p)
        return;
    memcpy(p, v, n);
    p[n] = 0;
    free(*dst);
    *dst = p;
}

static void mf_handle_line(const char *line, size_t n, ClManifest *out)
{
    if (!line || n == 0 || !out)
        return;
    size_t colon = (size_t)-1;
    for (size_t i = 0; i < n; i++)
    {
        if (line[i] == ':')
        {
            colon = i;
            break;
        }
    }
    if (colon == (size_t)-1)
        return;
    const char *key = line;
    size_t klen = colon;
    while (klen > 0 && (key[klen - 1] == ' ' || key[klen - 1] == '\t'))
        klen--;
    size_t vs = colon + 1;
    while (vs < n && (line[vs] == ' ' || line[vs] == '\t'))
        vs++;
    size_t ve = n;
    while (ve > vs && (line[ve - 1] == ' ' || line[ve - 1] == '\t'))
        ve--;
    if (mf_key_eq(key, klen, "Main-Class"))
        mf_set(&out->main_class, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Start-Class"))
        mf_set(&out->start_class, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Spring-Boot-Classes"))
        mf_set(&out->spring_boot_classes, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Spring-Boot-Lib"))
        mf_set(&out->spring_boot_lib, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Spring-Boot-Version"))
        mf_set(&out->spring_boot_version, line + vs, ve - vs);
}

static void mf_release_fields(ClManifest *m)
{
    if (!m)
        return;
    free(m->main_class);
    free(m->start_class);
    free(m->spring_boot_classes);
    free(m->spring_boot_lib);
    free(m->spring_boot_version);
    m->main_class = NULL;
    m->start_class = NULL;
    m->spring_boot_classes = NULL;
    m->spring_boot_lib = NULL;
    m->spring_boot_version = NULL;
}

static void mf_free_method(ClManifest *m)
{
    mf_release_fields(m);
}

static void mf_destroy_method(ClManifest *m)
{
    if (!m)
        return;
    mf_release_fields(m);
    free(m);
}

static int mf_read_method(ClManifest *out, const char *jar_path)
{
    if (!jar_path || !jar_path[0] || !out)
        return -1;
    mf_release_fields(out);
    uint8_t *data = NULL;
    size_t len = 0;
    if (cp_read_resource(jar_path, "META-INF/MANIFEST.MF", &data, &len) != 0 || !data)
        return -1;

    size_t i = 0;
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        i = 3;

    char *cur = NULL;
    size_t cur_len = 0, cur_cap = 0;
    while (i < len)
    {
        size_t start = i;
        while (i < len && data[i] != '\n' && data[i] != '\r')
            i++;
        size_t end = i;
        if (i < len)
        {
            if (data[i] == '\r' && i + 1 < len && data[i + 1] == '\n')
                i += 2;
            else
                i++;
        }
        if (start == end)
        {
            /* 主段结束：处理完当前逻辑行后停止，忽略后续 individual sections。 */
            if (cur)
            {
                mf_handle_line(cur, cur_len, out);
                free(cur);
                cur = NULL;
                cur_len = cur_cap = 0;
            }
            break;
        }
        if (data[start] == ' ' && cur)
        {
            size_t add = end - start - 1;
            if (cur_len + add + 1 > cur_cap)
            {
                size_t nc = cur_cap ? cur_cap * 2 : 64;
                while (nc < cur_len + add + 1)
                    nc *= 2;
                char *tmp = realloc(cur, nc);
                if (!tmp)
                {
                    free(cur);
                    cur = NULL;
                    break;
                }
                cur = tmp;
                cur_cap = nc;
            }
            memcpy(cur + cur_len, data + start + 1, add);
            cur_len += add;
            cur[cur_len] = 0;
        }
        else
        {
            if (cur)
            {
                mf_handle_line(cur, cur_len, out);
                free(cur);
                cur = NULL;
                cur_len = cur_cap = 0;
            }
            size_t n = end - start;
            cur = malloc(n + 1);
            if (!cur)
                break;
            memcpy(cur, data + start, n);
            cur[n] = 0;
            cur_len = n;
            cur_cap = n + 1;
        }
    }
    if (cur)
    {
        mf_handle_line(cur, cur_len, out);
        free(cur);
    }
    free(data);
    return 0;
}

static void mf_bind_methods(ClManifest *m)
{
    m->read = mf_read_method;
    m->free = mf_free_method;
    m->destroy = mf_destroy_method;
}

ClManifest *cl_manifest_create(void)
{
    ClManifest *m = (ClManifest *)calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    mf_bind_methods(m);
    return m;
}

void cl_manifest_destroy(ClManifest *m)
{
    if (!m)
        return;
    if (m->destroy)
        m->destroy(m);
    else
    {
        mf_release_fields(m);
        free(m);
    }
}