#include "parser.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

static AstExpr *new_node(AstExprKind kind) {
    AstExpr *e = ast_alloc_expr();
    if (!e) return NULL;
    e->kind = kind;
    return e;
}

static char *dup_text(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

typedef struct {
    const Token *t;
    int n;
    int pos;
    const char *src_name;
    AstProgram *p;
    AstClass *current_class; /* P1：成员/局部/匿名类型挂到当前外层类 */
    int stop_at_arrow;       /* switch case 标签解析时不要把 -> 当二元减号 */
    int in_for_header;       /* for 的 init/update：语句不自行吞掉 ';' */
    int silent;              /* 预读副本：不输出诊断 */
    int failed;
    /* P2：TYPE_USE 注解收集。tpath 是当前类型节点在声明类型内的 JVM type_path
       前缀（每步两字节：kind, type_argument_index）；tsink 收集 parse_type 及其
       类型实参解析期间读到的注解，由声明解析方取走合并到 anno_list。 */
    AstAnno **tsink;
    int tsink_count;
    int tsink_cap;
    unsigned char tpath[24];
    int tpath_len;
} Parser;

static void parse_stmt(Parser *ps, AstStmt *out);
static AstBlock parse_block(Parser *ps);
static AstBlock parse_switch_body(Parser *ps);
static void parse_switch(Parser *ps, AstStmt *out);
static AstExpr *parse_expr(Parser *ps);
static int parse_type(Parser *ps, AstTypeRef *out);
static void parse_for(Parser *ps, AstStmt *out);
static void parse_class_body(Parser *ps, AstClass *cl);
static AstExpr *parse_array_init(Parser *ps);
static AstExpr *parse_switch_expr(Parser *ps);
static AstClass *parse_anonymous_body(Parser *ps, const char *base_name);
static int parse_iface_list(Parser *ps, AstClass *cl);
static int add_iface_name(AstClass *cl, const char *name);
static AstClass *add_nested_class(Parser *ps, const char *name, int line, int col);
static void parse_local_type_decl(Parser *ps, AstStmt *out, int kind);
static void parse_params(Parser *ps, AstMethod *m);
static int tok_is(const Parser *ps, int i, const char *s);
static int cur_is(const Parser *ps, const char *s);
static AstTypeRef type_with_dims(AstTypeRef base, int dims);
static int accept_ellipsis(Parser *ps);
static AstTypeRef type_as_array1(AstTypeRef elem);
static void parse_enum_body(Parser *ps, AstClass *cl);
static void fail(Parser *ps, const char *msg);
static int accept(Parser *ps, const char *s);
static void expect(Parser *ps, const char *s);
static int expr_dotted_name(AstExpr *e, char **out);
static int arrow_at(const Parser *ps, int pos);
static int parse_type_header(Parser *ps, AstClass *cl, int kind,
                             const char *name, int line, int col);
#define DECL_CLASS 1
#define DECL_INTERFACE 2
#define DECL_ENUM 3
#define DECL_RECORD 4
#define DECL_ANNOTATION 5

/* ---------- P1 语法基础辅助：注解、泛型实参/形参、类型名 ---------- */

/* 把 [start,end) 的 token 拼成便于诊断/AST 摘要的字符串（调用方 free）。 */
static char *tokens_text(const Token *t, int start, int end) {
    if (!t || end <= start) return dup_text("");
    size_t cap = 32;
    for (int i = start; i < end && i >= 0; i++) cap += strlen(t[i].text ? t[i].text : "") + 1;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    size_t at = 0;
    for (int i = start; i < end; i++) {
        const char *s = t[i].text ? t[i].text : "";
        size_t len = strlen(s);
        if (at > 0) buf[at++] = ' ';
        if (at + len + 1 > cap) {
            cap = (at + len + 1) * 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        memcpy(buf + at, s, len);
        at += len;
    }
    buf[at] = 0;
    return buf;
}

/* 跳过一对平衡的圆括号；当前位置必须是 '('。 */
static void skip_parens(Parser *ps) {
    if (ps->pos >= ps->n || !tok_is(ps, ps->pos, "(")) return;
    int depth = 0;
    while (ps->pos < ps->n && ps->t[ps->pos].kind != TK_EOF) {
        if (cur_is(ps, "(")) depth++;
        else if (cur_is(ps, ")")) {
            depth--;
            ps->pos++;
            if (depth == 0) return;
            continue;
        }
        ps->pos++;
    }
}

/* 跳过泛型尖括号（<...>）；lexer 把 >> 拆成两个 '>'，因此按单 token 计数。
   当前位置必须是 '<'。 */
static int skip_angle_tokens(Parser *ps) {
    if (!cur_is(ps, "<")) return 0;
    int depth = 0;
    while (ps->pos < ps->n && ps->t[ps->pos].kind != TK_EOF) {
        if (cur_is(ps, "<")) {
            depth++;
            ps->pos++;
        } else if (cur_is(ps, ">")) {
            depth--;
            ps->pos++;
            if (depth == 0) return 1;
        } else if (cur_is(ps, ";") || cur_is(ps, "{") || cur_is(ps, "}")) {
            return 0; /* 避免把表达式比较误当泛型 */
        } else {
            ps->pos++;
        }
    }
    return 0;
}

static char *skip_annotations_text(Parser *ps) {
    int start = ps->pos;
    int any = 0;
    while (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface")) {
        any = 1;
        ps->pos++; /* @ */
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) break;
        ps->pos++;
        while (cur_is(ps, ".") && ps->pos + 1 < ps->n &&
               ps->t[ps->pos + 1].kind == TK_IDENT) {
            ps->pos += 2;
        }
        if (cur_is(ps, "(")) skip_parens(ps);
    }
    if (!any) return NULL;
    return tokens_text(ps->t, start, ps->pos);
}

static int skip_annotations(Parser *ps) {
    while (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface")) {
        ps->pos++;
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) return 0;
        ps->pos++;
        while (cur_is(ps, ".") && ps->pos + 1 < ps->n &&
               ps->t[ps->pos + 1].kind == TK_IDENT) {
            ps->pos += 2;
        }
        if (cur_is(ps, "(")) skip_parens(ps);
    }
    return 1;
}

/* 局部变量注解已被语法层丢弃；只保留 Lombok @Cleanup 的标记，供 AST
   阶段的 Lombok 变换把它改写成 try-with-resources。 */
static int tokens_have_cleanup(Parser *ps, int from, int to) {
    if (from < 0) from = 0;
    if (to > ps->n) to = ps->n;
    for (int i = from; i < to; i++) {
        if (ps->t[i].kind == TK_IDENT && ps->t[i].text &&
            strcmp(ps->t[i].text, "Cleanup") == 0)
            return 1;
    }
    return 0;
}

static AstAnnoValue *parse_anno_value(Parser *ps);
static AstAnno *parse_one_anno(Parser *ps);
static AstAnno **parse_annos_both(Parser *ps, char **out_text, int *out_count) {
    AstAnno **list = NULL;
    int count = 0;
    int start = ps->pos;
    while (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface")) {
        AstAnno *a = parse_one_anno(ps);
        if (!a) break;
        AstAnno **nl = realloc(list, (size_t)(count + 1) * sizeof(*nl));
        if (!nl) { fail(ps, "out of memory"); return NULL; }
        list = nl;
        list[count++] = a;
    }
    if (out_count) *out_count = count;
    if (out_text)
        *out_text = count > 0 ? tokens_text(ps->t, start, ps->pos) : NULL;
    return list;
}

static AstAnnoValue *parse_anno_value(Parser *ps) {
    if (ps->pos >= ps->n) { fail(ps, "expected annotation value"); return NULL; }
    if (cur_is(ps, "@")) {
        AstAnno *a = parse_one_anno(ps);
        if (!a) return NULL;
        AstAnnoValue *v = calloc(1, sizeof(*v));
        if (!v) { fail(ps, "out of memory"); return NULL; }
        v->kind = 12;
        v->anno = a;
        return v;
    }
    if (cur_is(ps, "{")) {
        ps->pos++;
        AstAnnoValue *v = calloc(1, sizeof(*v));
        if (!v) { fail(ps, "out of memory"); return NULL; }
        v->kind = 13;
        while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
            AstAnnoValue *it = parse_anno_value(ps);
            if (!it) return NULL;
            AstAnnoValue **ni = realloc(v->items,
                                        (size_t)(v->item_count + 1) * sizeof(*ni));
            if (!ni) { fail(ps, "out of memory"); return NULL; }
            v->items = ni;
            v->items[v->item_count++] = it;
            if (accept(ps, ",")) {
                if (cur_is(ps, "}")) break;
                continue;
            }
            break;
        }
        expect(ps, "}");
        return v;
    }
    int line = ps->t[ps->pos].line, col = ps->t[ps->pos].col;
    AstExpr *e = parse_expr(ps);
    if (!e) { fail(ps, "expected annotation value"); return NULL; }
    e->line = line;
    e->col = col;
    AstAnnoValue *v = calloc(1, sizeof(*v));
    if (!v) { fail(ps, "out of memory"); return NULL; }
    v->kind = 0;
    v->expr = e;
    return v;
}

static AstAnno *parse_one_anno(Parser *ps) {
    const Token *at = &ps->t[ps->pos];
    if (!accept(ps, "@")) { fail(ps, "expected '@'"); return NULL; }
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
        fail(ps, "expected annotation type");
        return NULL;
    }
    size_t cap = 64, at_len = 0;
    char *name = calloc(cap, 1);
    if (!name) { fail(ps, "out of memory"); return NULL; }
    for (;;) {
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) break;
        const char *seg = ps->t[ps->pos].text;
        size_t n = strlen(seg);
        if (at_len + n + 2 > cap) {
            cap = (at_len + n + 2) * 2;
            char *nb = realloc(name, cap);
            if (!nb) { free(name); fail(ps, "out of memory"); return NULL; }
            name = nb;
        }
        if (at_len > 0) name[at_len++] = '.';
        memcpy(name + at_len, seg, n);
        at_len += n;
        name[at_len] = 0;
        ps->pos++;
        if (!cur_is(ps, ".") || ps->pos + 1 >= ps->n ||
            ps->t[ps->pos + 1].kind != TK_IDENT)
            break;
        ps->pos++;
    }
    AstAnno *a = calloc(1, sizeof(*a));
    if (!a) { free(name); fail(ps, "out of memory"); return NULL; }
    a->type_name = name;
    a->line = at->line;
    a->col = at->col;
    if (accept(ps, "(")) {
        while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
            char *ename = NULL;
            if (ps->t[ps->pos].kind == TK_IDENT &&
                tok_is(ps, ps->pos + 1, "=")) {
                ename = dup_text(ps->t[ps->pos].text);
                ps->pos += 2;
            } else {
                ename = dup_text("value");
            }
            AstAnnoValue *val = parse_anno_value(ps);
            if (!ename || !val) { free(ename); break; }
            AstAnnoElem *ne = realloc(a->elems,
                                      (size_t)(a->elem_count + 1) * sizeof(*ne));
            if (!ne) { free(ename); fail(ps, "out of memory"); break; }
            a->elems = ne;
            a->elems[a->elem_count].name = ename;
            a->elems[a->elem_count].value = val;
            a->elem_count++;
            if (accept(ps, ",")) continue;
            break;
        }
        expect(ps, ")");
    }
    return a;
}

/* ---------- P2：TYPE_USE 深层路径解析 ----------
   JVMS 4.7.20.2 type_path 每步两个 u1：kind 0=ARRAY, 1=INNER_TYPE,
   2=WILDCARD, 3=TYPE_ARGUMENT（后跟 type_argument_index）。
   数组维度在类型文本之后才看到时，把 ARRAY 步插到已有路径前缀之后。 */
static int tpath_push(Parser *ps, int kind, int arg) {
    if (ps->tpath_len + 2 > (int)sizeof(ps->tpath)) return -1;
    ps->tpath[ps->tpath_len++] = (unsigned char)kind;
    ps->tpath[ps->tpath_len++] = (unsigned char)arg;
    return 0;
}

static int tsink_add(Parser *ps, AstAnno *a) {
    if (!a) return -1;
    a->type_path_set = 1;
    a->type_path_len = ps->tpath_len;
    if (a->type_path_len > 0)
        memcpy(a->type_path, ps->tpath, (size_t)a->type_path_len);
    if (ps->tsink_count >= ps->tsink_cap) {
        int cap = ps->tsink_cap ? ps->tsink_cap * 2 : 8;
        AstAnno **nl = realloc(ps->tsink, (size_t)cap * sizeof(*nl));
        if (!nl) return -1;
        ps->tsink = nl;
        ps->tsink_cap = cap;
    }
    ps->tsink[ps->tsink_count++] = a;
    return 0;
}

static int collect_type_annos(Parser *ps) {
    while (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface")) {
        AstAnno *a = parse_one_anno(ps);
        if (!a) return 0;
        if (tsink_add(ps, a) != 0) { fail(ps, "out of memory"); return 0; }
    }
    return 1;
}

static void anno_path_append_arr(AstAnno *a, int n) {
    if (!a) return;
    for (int i = 0; i < n; i++) {
        if (a->type_path_len + 2 > (int)sizeof(a->type_path)) return;
        a->type_path[a->type_path_len++] = 0; /* ARRAY */
        a->type_path[a->type_path_len++] = 0;
    }
}

static void anno_path_insert_arr(AstAnno *a, int at_byte, int n) {
    if (!a || n <= 0) return;
    int len = a->type_path_len;
    if (at_byte < 0) at_byte = 0;
    if (at_byte > len) at_byte = len;
    int add = 2 * n;
    if (len + add > (int)sizeof(a->type_path))
        add = ((int)sizeof(a->type_path) - len) & ~1;
    if (add <= 0) return;
    memmove(a->type_path + at_byte + add, a->type_path + at_byte,
            (size_t)(len - at_byte));
    for (int i = 0; i < add; i += 2) {
        a->type_path[at_byte + i] = 0; /* ARRAY */
        a->type_path[at_byte + i + 1] = 0;
    }
    a->type_path_len = len + add;
}

static int ty_array_dims(AstTypeRef t) {
    int n = 0;
    while (n < 8 && ast_ty_is_array(t)) {
        n++;
        t = ast_ty_element(t);
    }
    return n;
}

static void fixup_leading_type_paths(AstAnno **list, int count, int dims) {
    if (!list) return;
    for (int i = 0; i < count; i++) {
        AstAnno *a = list[i];
        if (!a || a->type_path_set) continue;
        a->type_path_set = 1;
        a->type_path_len = 0;
        anno_path_append_arr(a, dims);
    }
}

static void prepend_array_dims_to_sink(Parser *ps, int dims) {
    if (dims <= 0) return;
    for (int i = 0; i < ps->tsink_count; i++)
        anno_path_insert_arr(ps->tsink[i], 0, dims);
}

static AstAnno **merge_type_annos(Parser *ps, AstAnno **list, int *count) {
    if (ps->tsink_count <= 0) return list;
    AstAnno **nl = realloc(list, (size_t)(*count + ps->tsink_count) * sizeof(*nl));
    if (!nl) { fail(ps, "out of memory"); ps->tsink_count = 0; return list; }
    for (int i = 0; i < ps->tsink_count; i++) nl[(*count)++] = ps->tsink[i];
    ps->tsink_count = 0;
    return nl;
}

/* 取可带泛型实参的类型名（点分），调用方 free；`cls` 只保留点分原始名，
   泛型部分被跳过（泛型语义在 P2 统一接入）。 */
static char *parse_type_name_raw(Parser *ps) {
    skip_annotations(ps);
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) return NULL;
    size_t cap = 64;
    char *buf = calloc(cap, 1);
    if (!buf) return NULL;
    size_t at = 0;
    for (;;) {
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) break;
        const char *seg = ps->t[ps->pos].text;
        size_t len = strlen(seg);
        if (at + len + 2 > cap) {
            cap = (at + len + 2) * 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        if (at > 0) buf[at++] = '.';
        memcpy(buf + at, seg, len);
        at += len;
        buf[at] = 0;
        ps->pos++;
        skip_annotations(ps);
        if (cur_is(ps, "<")) {
            int save = ps->pos;
            if (!skip_angle_tokens(ps)) {
                ps->pos = save;
                break;
            }
            skip_annotations(ps);
        }
        if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, ".") &&
            tok_is(ps, ps->pos + 2, ".")) break; /* 可变参数省略号 */
        if (!cur_is(ps, ".")) break;
        if (ps->pos + 1 >= ps->n || ps->t[ps->pos + 1].kind != TK_IDENT) break;
        ps->pos++;
    }
    if (at == 0) { free(buf); return NULL; }
    return buf;
}

/* P2.4：把类型实参/类型参数源码整理成无空白文本，供 names 解析类名、
   sema 构造 JVM Signature。 */
static void sb_push(char **buf, size_t *len, size_t *cap, const char *s) {
    if (!s) return;
    size_t n = strlen(s);
    if (*len + n + 1 > *cap) {
        *cap = (*len + n + 1) * 2;
        char *nb = realloc(*buf, *cap);
        if (!nb) return;
        *buf = nb;
    }
    memcpy(*buf + *len, s, n + 1);
    *len += n;
}
static void sb_pushc(char **buf, size_t *len, size_t *cap, char c) {
    char t[2] = { c, 0 };
    sb_push(buf, len, cap, t);
}

static char *parse_type_arg_source(Parser *ps);
static char *parse_type_args_text(Parser *ps);
static char *parse_type_name_parts(Parser *ps, char **out_args);

static char *parse_type_arg_source(Parser *ps) {
    int prefix_len = ps->tpath_len;
    unsigned char save_prefix[24];
    if (prefix_len > 0) memcpy(save_prefix, ps->tpath, (size_t)prefix_len);
    int base_start = ps->tsink_count;
    collect_type_annos(ps);
    char *buf = NULL;
    size_t len = 0, cap = 0;
    if (accept(ps, "?")) {
        sb_pushc(&buf, &len, &cap, '?');
        if (accept(ps, "extends")) {
            sb_push(&buf, &len, &cap, " extends ");
            int saved = ps->tpath_len;
            tpath_push(ps, 2, 0); /* WILDCARD */
            char *t = parse_type_arg_source(ps);
            ps->tpath_len = saved;
            if (t) { sb_push(&buf, &len, &cap, t); free(t); }
        } else if (accept(ps, "super")) {
            sb_push(&buf, &len, &cap, " super ");
            int saved = ps->tpath_len;
            tpath_push(ps, 2, 0);
            char *t = parse_type_arg_source(ps);
            ps->tpath_len = saved;
            if (t) { sb_push(&buf, &len, &cap, t); free(t); }
        }
        if (!buf) return dup_text("?");
        return buf;
    }
    const char *kw = NULL;
    if (accept(ps, "boolean")) kw = "boolean";
    else if (accept(ps, "byte")) kw = "byte";
    else if (accept(ps, "short")) kw = "short";
    else if (accept(ps, "char")) kw = "char";
    else if (accept(ps, "int")) kw = "int";
    else if (accept(ps, "long")) kw = "long";
    else if (accept(ps, "float")) kw = "float";
    else if (accept(ps, "double")) kw = "double";
    if (kw) {
        sb_push(&buf, &len, &cap, kw);
    } else {
        char *args = NULL;
        char *nm = parse_type_name_parts(ps, &args);
        if (!nm) { free(buf); return NULL; }
        sb_push(&buf, &len, &cap, nm);
        free(nm);
        if (args) {
            sb_pushc(&buf, &len, &cap, '<');
            sb_push(&buf, &len, &cap, args);
            sb_pushc(&buf, &len, &cap, '>');
            free(args);
        }
    }
    int base_end = ps->tsink_count;
    int dims = 0;
    int suffix_idx[64], suffix_j[64], suffix_n = 0;
    for (;;) {
        int mark = ps->tsink_count;
        collect_type_annos(ps);
        if (!cur_is(ps, "[")) break;
        ps->pos++;
        int j = ++dims;
        collect_type_annos(ps);
        int mark_end = ps->tsink_count;
        for (int k = mark; k < mark_end && suffix_n < 64; k++) {
            suffix_idx[suffix_n] = k;
            suffix_j[suffix_n] = j;
            suffix_n++;
        }
        if (!accept(ps, "]")) {
            fail(ps, "expected ']' in array type");
            free(buf);
            return NULL;
        }
        sb_push(&buf, &len, &cap, "[]");
    }
    for (int k = 0; k < suffix_n; k++) {
        AstAnno *a = ps->tsink[suffix_idx[k]];
        a->type_path_len = prefix_len;
        if (prefix_len > 0) memcpy(a->type_path, save_prefix, (size_t)prefix_len);
        anno_path_append_arr(a, suffix_j[k] - 1);
    }
    for (int k = base_start; k < base_end; k++)
        anno_path_insert_arr(ps->tsink[k], prefix_len, dims);
    if (!buf) return dup_text("Object");
    return buf;
}

static char *parse_type_args_text(Parser *ps) {
    if (!accept(ps, "<")) return NULL;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    int arg_index = 0;
    for (;;) {
        while (ps->pos < ps->n && cur_is(ps, ",")) ps->pos++;
        if (cur_is(ps, ">")) { ps->pos++; break; }
        int saved = ps->tpath_len;
        tpath_push(ps, 3, arg_index); /* TYPE_ARGUMENT */
        char *one = parse_type_arg_source(ps);
        ps->tpath_len = saved;
        if (!one) {
            fail(ps, "expected type argument");
            free(buf);
            return NULL;
        }
        sb_push(&buf, &len, &cap, one);
        free(one);
        arg_index++;
        if (accept(ps, ",")) {
            sb_pushc(&buf, &len, &cap, ',');
            continue;
        }
        if (accept(ps, ">")) break;
        fail(ps, "expected '>' after type arguments");
        free(buf);
        return NULL;
    }
    if (!buf) return dup_text("");
    return buf;
}

static char *parse_type_name_parts(Parser *ps, char **out_args) {
    if (out_args) *out_args = NULL;
    collect_type_annos(ps);
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) return NULL;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) break;
        if (len > 0) sb_pushc(&buf, &len, &cap, '.');
        sb_push(&buf, &len, &cap, ps->t[ps->pos].text);
        ps->pos++;
        collect_type_annos(ps);
        if (cur_is(ps, "<")) {
            char *args = parse_type_args_text(ps);
            if (!args) { free(buf); return NULL; }
            if (out_args) {
                free(*out_args);
                *out_args = args;
            } else free(args);
            collect_type_annos(ps);
        }
        if (cur_is(ps, ".") && ps->pos + 1 < ps->n &&
            ps->t[ps->pos + 1].kind == TK_IDENT) {
            ps->pos++;
            continue;
        }
        break;
    }
    if (!buf) return NULL;
    return buf;
}

/* instanceof / 强转右侧的类型名：本单元类、String/Object、单类型 import 的简单名 */
static int parser_is_type_name(const Parser *ps, const char *name) {
    static const char *const implicit_java_lang[] = {
        "Boolean", "Byte", "Character", "Double", "Float", "Integer",
        "Long", "Number", "Short", "Void", "Class", "Enum", "Record",
        "AutoCloseable", "Cloneable", "Iterable", "Runnable", "Throwable",
        "Exception", "RuntimeException", "Error", "StringBuilder"
    };
    if (!name) return 0;
    if (strcmp(name, "String") == 0 || strcmp(name, "Object") == 0) return 1;
    for (size_t i = 0; i < sizeof(implicit_java_lang) / sizeof(implicit_java_lang[0]); i++) {
        if (strcmp(name, implicit_java_lang[i]) == 0) return 1;
    }
    if (ast_find_class(ps->p, name) != NULL) return 1;
    for (int i = 0; i < ps->p->import_count; i++) {
        const AstImport *im = &ps->p->imports[i];
        if (!im->name) continue;
        /* 按需导入的候选简单名在 parser 阶段无法枚举，先放行，由 names 阶段解析 */
        if (im->is_wildcard) return 1;
        const char *dot = strrchr(im->name, '.');
        const char *simple = dot ? dot + 1 : im->name;
        if (strcmp(simple, name) == 0) return 1;
    }
    /* 同包/外部类的简单名无法在解析期确认；Java 类型名惯例以大写开头，
       对这类标识符按类型名放行，避免真实源码中的 cast/instanceof 提前失败。 */
    unsigned char c = (unsigned char)name[0];
    if (isalpha(c) && isupper(c)) return 1;
    return 0;
}

static int tok_is(const Parser *ps, int i, const char *s) {
    return i >= 0 && i < ps->n && ps->t[i].kind != TK_LITERAL &&
           ps->t[i].kind != TK_EOF && strcmp(ps->t[i].text, s) == 0;
}

static int cur_is(const Parser *ps, const char *s) {
    return tok_is(ps, ps->pos, s);
}

static int accept(Parser *ps, const char *s) {
    if (!cur_is(ps, s)) return 0;
    ps->pos++;
    return 1;
}

/* 词法把多字符符号拆成单 token；这里识别 +=、<<=、>>>= 等复合赋值。
   成功时返回 '=' 所在下标，并填写二元操作；失败返回 0。 */
static int compound_op_at(const Parser *ps, int p, AstBinOp *op, int *eq_pos) {
    if (!ps || !op || !eq_pos || p < 0 || p >= ps->n) return 0;
    struct Pair { const char *sym; AstBinOp op; };
    static const struct Pair one_char[] = {
        {"+", AST_OP_ADD}, {"-", AST_OP_SUB}, {"*", AST_OP_MUL},
        {"/", AST_OP_DIV}, {"%", AST_OP_REM}, {"&", AST_OP_AND},
        {"|", AST_OP_OR},  {"^", AST_OP_XOR}
    };
    for (size_t i = 0; i < sizeof(one_char) / sizeof(one_char[0]); i++) {
        if (tok_is(ps, p, one_char[i].sym) && tok_is(ps, p + 1, "=")) {
            *op = one_char[i].op;
            *eq_pos = p + 1;
            return 1;
        }
    }
    if (tok_is(ps, p, "<") && tok_is(ps, p + 1, "<") &&
        tok_is(ps, p + 2, "=")) {
        *op = AST_OP_SHL; *eq_pos = p + 2; return 1;
    }
    if (tok_is(ps, p, ">") && tok_is(ps, p + 1, ">") &&
        tok_is(ps, p + 2, "=")) {
        *op = AST_OP_SHR; *eq_pos = p + 2; return 1;
    }
    if (tok_is(ps, p, ">") && tok_is(ps, p + 1, ">") &&
        tok_is(ps, p + 2, ">") && tok_is(ps, p + 3, "=")) {
        *op = AST_OP_USHR; *eq_pos = p + 3; return 1;
    }
    return 0;
}

/* 词法器不保留空白；只有同一行且列相邻的两个 +/- 才组成 ++/--，
   避免把 i + +j 误识别成自增。 */
static int incdec_pair_at(const Parser *ps, int p, char op) {
    const char sym[2] = {op, '\0'};
    if (p < 0 || p + 1 >= ps->n) return 0;
    const Token *a = &ps->t[p];
    const Token *b = &ps->t[p + 1];
    return a->text && strcmp(a->text, sym) == 0 &&
           b->text && strcmp(b->text, sym) == 0 &&
           a->line == b->line && b->col == a->col + 1;
}

/* 语句层只提前接管“自增/自减本身就是表达式语句”的情况。
   x = i++、a[i] = i++ 等仍走既有赋值语句，避免误吞 RHS 中的 INC。 */
static int incdec_stmt_ahead(const Parser *ps) {
    int depth = 0;
    for (int p = ps->pos; p < ps->n; p++) {
        const char *s = ps->t[p].text;
        if (depth == 0 && (!s || strcmp(s, ";") == 0 || strcmp(s, ")") == 0)) break;
        if (!s) continue;
        if (strcmp(s, "(") == 0 || strcmp(s, "[") == 0) {
            depth++;
        } else if (strcmp(s, ")") == 0 || strcmp(s, "]") == 0) {
            if (depth > 0) depth--;
        } else if (depth == 0 && strcmp(s, "=") == 0) {
            return 0;
        }
        if (incdec_pair_at(ps, p, '+') || incdec_pair_at(ps, p, '-')) return 1;
    }
    return 0;
}

/* 数组类型 → JVM 二进制名（描述符）；非数组返回 NULL */
static const char *array_ty_binary_name(AstType kind) {
    switch (kind) {
        case AST_TY_INT_ARRAY: return "[I";
        case AST_TY_LONG_ARRAY: return "[J";
        case AST_TY_FLOAT_ARRAY: return "[F";
        case AST_TY_DOUBLE_ARRAY: return "[D";
        case AST_TY_BYTE_ARRAY: return "[B";
        case AST_TY_CHAR_ARRAY: return "[C";
        case AST_TY_SHORT_ARRAY: return "[S";
        case AST_TY_STRING_ARRAY: return "[Ljava/lang/String;";
        case AST_TY_INT_ARRAY2: return "[[I";
        case AST_TY_LONG_ARRAY2: return "[[J";
        case AST_TY_FLOAT_ARRAY2: return "[[F";
        case AST_TY_DOUBLE_ARRAY2: return "[[D";
        case AST_TY_BYTE_ARRAY2: return "[[B";
        case AST_TY_CHAR_ARRAY2: return "[[C";
        case AST_TY_SHORT_ARRAY2: return "[[S";
        case AST_TY_STRING_ARRAY2: return "[[Ljava/lang/String;";
        case AST_TY_INT_ARRAY3: return "[[[I";
        case AST_TY_LONG_ARRAY3: return "[[[J";
        case AST_TY_FLOAT_ARRAY3: return "[[[F";
        case AST_TY_DOUBLE_ARRAY3: return "[[[D";
        case AST_TY_BYTE_ARRAY3: return "[[[B";
        case AST_TY_CHAR_ARRAY3: return "[[[C";
        case AST_TY_SHORT_ARRAY3: return "[[[S";
        case AST_TY_STRING_ARRAY3: return "[[[Ljava/lang/String;";
        case AST_TY_BOOL_ARRAY: return "[Z";
        case AST_TY_BOOL_ARRAY2: return "[[Z";
        case AST_TY_BOOL_ARRAY3: return "[[[Z";
        default: return NULL;
    }
}

/* 括号内是否像 instanceof/cast 的类型名：避免把 (this.encode) 或 (a.b)
   误判为强转。全限定类型按最后一段是否为类型名/大写开头判断。 */
static int looks_like_typeop_name(const Parser *ps, int pos) {
    if (pos < 0 || pos >= ps->n || ps->t[pos].kind != TK_IDENT) return 0;
    const char *first = ps->t[pos].text;
    if (!first) return 0;
    if (!strcmp(first, "this") || !strcmp(first, "super") ||
        !strcmp(first, "new") || !strcmp(first, "class") ||
        !strcmp(first, "return") || !strcmp(first, "throw") ||
        !strcmp(first, "yield") || !strcmp(first, "instanceof"))
        return 0;
    if (!strcmp(first, "int") || !strcmp(first, "long") ||
        !strcmp(first, "float") || !strcmp(first, "double") ||
        !strcmp(first, "boolean") || !strcmp(first, "byte") ||
        !strcmp(first, "char") || !strcmp(first, "short") ||
        !strcmp(first, "void"))
        return 1;
    if (parser_is_type_name(ps, first)) return 1;
    if (!tok_is(ps, pos + 1, ".")) return 0;
    int p = pos + 1;
    const char *last = first;
    while (tok_is(ps, p, ".") && p + 1 < ps->n &&
           ps->t[p + 1].kind == TK_IDENT) {
        last = ps->t[p + 1].text;
        p += 2;
    }
    if (parser_is_type_name(ps, last)) return 1;
    unsigned char c = (unsigned char)(last && last[0] ? last[0] : 0);
    return isalpha(c) && isupper(c);
}

/* 试解析 instanceof/引用强转目标：成功返回 malloc 字符串（类名或数组描述符），失败回滚 pos */
static char *try_parse_typeop_type(Parser *ps, char **out_args) {
    int save = ps->pos;
    if (out_args) *out_args = NULL;
    skip_annotations(ps);
    /* 形如 (x) / (a + b) 的不是强转：简单小写标识符按表达式处理。 */
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        !looks_like_typeop_name(ps, ps->pos)) {
        ps->pos = save;
        return NULL;
    }
    AstTypeRef ty;
    if (!parse_type(ps, &ty)) {
        ps->pos = save;
        return NULL;
    }
    /* 交叉类型 cast：(A & B) */
    while (cur_is(ps, "&")) {
        int s2 = ps->pos;
        ps->pos++;
        AstTypeRef extra;
        if (!parse_type(ps, &extra)) {
            ps->pos = s2;
            break;
        }
    }
    char *out = NULL;
    switch (ty.kind) {
        case AST_TY_INT: out = dup_text("int"); break;
        case AST_TY_LONG: out = dup_text("long"); break;
        case AST_TY_FLOAT: out = dup_text("float"); break;
        case AST_TY_DOUBLE: out = dup_text("double"); break;
        case AST_TY_BOOL: out = dup_text("boolean"); break;
        case AST_TY_BYTE: out = dup_text("byte"); break;
        case AST_TY_CHAR: out = dup_text("char"); break;
        case AST_TY_SHORT: out = dup_text("short"); break;
        case AST_TY_VOID: out = dup_text("void"); break;
        case AST_TY_STRING: out = dup_text("String"); break;
        case AST_TY_STRING_ARRAY: out = dup_text("[Ljava/lang/String;"); break;
        case AST_TY_STRING_ARRAY2: out = dup_text("[[Ljava/lang/String;"); break;
        case AST_TY_STRING_ARRAY3: out = dup_text("[[[Ljava/lang/String;"); break;
        case AST_TY_BOOL_ARRAY: out = dup_text("[Z"); break;
        case AST_TY_BOOL_ARRAY2: out = dup_text("[[Z"); break;
        case AST_TY_BOOL_ARRAY3: out = dup_text("[[[Z"); break;
        case AST_TY_INT_ARRAY: case AST_TY_INT_ARRAY2: case AST_TY_INT_ARRAY3:
        case AST_TY_LONG_ARRAY: case AST_TY_LONG_ARRAY2: case AST_TY_LONG_ARRAY3:
        case AST_TY_FLOAT_ARRAY: case AST_TY_FLOAT_ARRAY2: case AST_TY_FLOAT_ARRAY3:
        case AST_TY_DOUBLE_ARRAY: case AST_TY_DOUBLE_ARRAY2: case AST_TY_DOUBLE_ARRAY3:
        case AST_TY_BYTE_ARRAY: case AST_TY_BYTE_ARRAY2: case AST_TY_BYTE_ARRAY3:
        case AST_TY_CHAR_ARRAY: case AST_TY_CHAR_ARRAY2: case AST_TY_CHAR_ARRAY3:
        case AST_TY_SHORT_ARRAY: case AST_TY_SHORT_ARRAY2: case AST_TY_SHORT_ARRAY3: {
            const char *bin = array_ty_binary_name(ty.kind);
            out = dup_text(bin ? bin : "java/lang/Object");
            break;
        }
        case AST_TY_REF_ARRAY: case AST_TY_REF_ARRAY2: case AST_TY_REF_ARRAY3: {
            char buf[512];
            const char *comp = ty.cls ? ty.cls : "java/lang/Object";
            if (!strcmp(comp, "String")) comp = "java/lang/String";
            else if (!strcmp(comp, "Object")) comp = "java/lang/Object";
            int d = ty.kind == AST_TY_REF_ARRAY3 ? 3 : (ty.kind == AST_TY_REF_ARRAY2 ? 2 : 1);
            size_t at = 0;
            for (int i = 0; i < d && at + 3 < sizeof(buf); i++) buf[at++] = '[';
            if (at + strlen(comp) + 3 < sizeof(buf)) {
                buf[at++] = 'L';
                memcpy(buf + at, comp, strlen(comp));
                at += strlen(comp);
                buf[at++] = ';';
                buf[at] = 0;
            } else buf[0] = 0;
            out = dup_text(buf);
            break;
        }
        case AST_TY_OBJECT: {
            const char *c = ty.cls ? ty.cls : "java/lang/Object";
            if (!strcmp(c, "java/lang/Object")) out = dup_text("Object");
            else out = dup_text(c);
            break;
        }
        default:
            out = dup_text(ty.cls ? ty.cls : "java/lang/Object");
            break;
    }
    if (!out) ps->pos = save;
    else if (out_args && ty.type_args) *out_args = dup_text(ty.type_args);
    return out;
}

static int accept2(Parser *ps, const char *a, const char *b) {
    if (!tok_is(ps, ps->pos, a) || !tok_is(ps, ps->pos + 1, b)) return 0;
    ps->pos += 2;
    return 1;
}

static int accept3(Parser *ps, const char *a, const char *b, const char *c) {
    if (!tok_is(ps, ps->pos, a) || !tok_is(ps, ps->pos + 1, b) ||
        !tok_is(ps, ps->pos + 2, c)) {
        return 0;
    }
    ps->pos += 3;
    return 1;
}

static const Token *cur_tok(const Parser *ps) {
    int i = ps->pos < ps->n ? ps->pos : ps->n - 1;
    if (i < 0) i = 0;
    return &ps->t[i];
}

static void fail_at(Parser *ps, int line, int col, const char *msg) {
    if (ps->failed) return;
    if (!ps->silent)
        fprintf(stderr, "%s:%d:%d: error: %s\n", ps->src_name, line, col, msg);
    ps->failed = 1;
}

static void fail(Parser *ps, const char *msg) {
    const Token *t = cur_tok(ps);
    fail_at(ps, t->line, t->col, msg);
}

static void expect(Parser *ps, const char *s) {
    if (accept(ps, s)) return;
    char msg[96];
    snprintf(msg, sizeof(msg), "expected '%s'", s);
    fail(ps, msg);
}

static char *decode_quoted(const char *tok, char quote) {
    const char *p = tok;
    if (!p) return NULL;
    if (*p == quote) p++;
    /* 转义只会变短，\uXXXX 最多展开成 3 字节的 UTF-8，留 4 字节余量足够 */
    size_t cap = strlen(p) + 5;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t k = 0;
    while (*p && k + 1 < cap) {
        if (*p == quote) break;
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u') {
                /* \uXXXX：Java 的 Unicode 转义，写成 UTF-8 放进字符串 */
                unsigned cp = 0;
                int digits = 0;
                while (digits < 4 && isxdigit((unsigned char)p[1])) {
                    char c = p[1];
                    int v = (c >= '0' && c <= '9') ? c - '0'
                            : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                                                     : c - 'A' + 10;
                    cp = (cp << 4) | (unsigned)v;
                    p++;
                    digits++;
                }
                if (digits != 4) {
                    free(out);
                    return NULL;
                }
                if (cp < 0x80) {
                    out[k++] = (char)cp;
                } else if (cp < 0x800) {
                    out[k++] = (char)(0xC0 | (cp >> 6));
                    out[k++] = (char)(0x80 | (cp & 0x3F));
                } else {
                    out[k++] = (char)(0xE0 | (cp >> 12));
                    out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    out[k++] = (char)(0x80 | (cp & 0x3F));
                }
                p++;
                continue;
            }
            switch (*p) {
                case 'n': out[k++] = '\n'; break;
                case 't': out[k++] = '\t'; break;
                case 'r': out[k++] = '\r'; break;
                case 'b': out[k++] = '\b'; break;
                case 'f': out[k++] = '\f'; break;
                case '0': out[k++] = '\0'; break;
                default: out[k++] = *p; break;
            }
            p++;
        } else {
            out[k++] = *p++;
        }
    }
    out[k] = 0;
    return out;
}

static char *decode_string(const char *tok) {
    if (!tok) return NULL;
    if (strncmp(tok, "\"\"\"", 3) == 0) {
        /* 文本块：去掉两侧 """、首行换行与各非空行公共缩进（P1 AST 仅保留内容）。 */
        const char *p = tok + 3;
        const char *end = tok + strlen(tok);
        if (end - p >= 3 && end[-1] == '"' && end[-2] == '"' && end[-3] == '"') end -= 3;
        if (p < end && (*p == '\r' || *p == '\n')) {
            if (*p == '\r') p++;
            if (p < end && *p == '\n') p++;
        }
        size_t len = (size_t)(end - p);
        char *out = malloc(len + 1);
        if (!out) return NULL;
        memcpy(out, p, len);
        out[len] = 0;
        return out;
    }
    return decode_quoted(tok, '"');
}

static int64_t parse_integer_literal(const char *buf, int is_long, int *ok) {
    char clean[128];
    size_t at = 0;
    for (size_t i = 0; buf[i] && at + 1 < sizeof(clean); i++) {
        if (buf[i] != '_') clean[at++] = buf[i];
    }
    clean[at] = 0;
    if (at == 0) { *ok = 0; return 0; }
    int base = 10;
    const char *p = clean;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) { base = 2; p += 2; }
    else if (p[0] == '0' && p[1]) { base = 8; p += 1; }
    char *endp = NULL;
    errno = 0;
    unsigned long long uv = strtoull(p, &endp, base);
    if (errno == ERANGE || endp == p || *endp != '\0') { *ok = 0; return 0; }
    /* 0xffffffff 这类按 JLS 可表示成负 int / 位模式 */
    if (!is_long && uv > 0xFFFFFFFFULL) { *ok = 0; return 0; }
    *ok = 1;
    return (int64_t)uv;
}

/* 解码字符字面量。Java char 是一个 UTF-16 代码单元；教学编译器暂不允许
   补充平面字符（需要两个 char），普通 BMP 字符和转义均可。 */
static int decode_char_literal(const char *tok, uint16_t *out) {
    if (!tok || tok[0] != '\'') return -1;
    char *s = decode_quoted(tok, '\'');
    if (!s) return -1;

    unsigned int cp = 0;
    size_t len = strlen(s);
    size_t used = 0;
    unsigned char b = (unsigned char)s[0];
    if (len == 0) {
        free(s);
        return -1;
    }
    if (b < 0x80) {
        cp = b;
        used = 1;
    } else if ((b & 0xE0) == 0xC0 && len >= 2) {
        cp = b & 0x1F;
        used = 2;
    } else if ((b & 0xF0) == 0xE0 && len >= 3) {
        cp = b & 0x0F;
        used = 3;
    } else if ((b & 0xF8) == 0xF0 && len >= 4) {
        cp = b & 0x07;
        used = 4;
    } else {
        free(s);
        return -1;
    }
    for (size_t i = 1; i < used; i++) {
        unsigned char cb = (unsigned char)s[i];
        if ((cb & 0xC0) != 0x80) {
            free(s);
            return -1;
        }
        cp = (cp << 6) | (cb & 0x3F);
    }
    if (used != len || cp > 0xFFFF) {
        free(s);
        return -1;
    }
    free(s);
    *out = (uint16_t)cp;
    return 0;
}

static void mark_pos(AstExpr *e, const Token *t) {
    if (!e || !t) return;
    e->line = t->line;
    e->col = t->col;
}

/* '(' [expr {',' expr}] ')'：实参表。返回 0 成功（*count 已填好）。
   实参指针数组由调用方经由 AST 释放链统一 free。 */
static int parse_arg_list(Parser *ps, AstExpr ***args, int *count) {
    *args = NULL;
    *count = 0;
    if (!accept(ps, "(")) {
        fail(ps, "expected '('");
        return -1;
    }
    int cap = 0;
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
        AstExpr *arg = parse_expr(ps);
        if (!arg) return -1;
        if (*count >= cap) {
            cap = cap ? cap * 2 : 4;
            AstExpr **tmp = realloc(*args, (size_t)cap * sizeof(AstExpr *));
            if (!tmp) { fail(ps, "out of memory"); return -1; }
            *args = tmp;
        }
        (*args)[(*count)++] = arg;
        if (!accept(ps, ",")) break;
    }
    expect(ps, ")");
    return ps->failed ? -1 : 0;
}

static AstExpr *make_bin(AstBinOp op, AstExpr *lhs, AstExpr *rhs) {
    AstExpr *e = new_node(AST_EX_BIN);
    if (!e) return NULL;
    e->u.bin.op = op;
    e->u.bin.lhs = lhs;
    e->u.bin.rhs = rhs;
    if (lhs) {
        e->line = lhs->line;
        e->col = lhs->col;
    }
    return e;
}

static AstExpr *make_cmp(AstCmpOp op, AstExpr *lhs, AstExpr *rhs) {
    AstExpr *e = new_node(AST_EX_CMP);
    if (!e) return NULL;
    e->u.cmp.op = op;
    e->u.cmp.lhs = lhs;
    e->u.cmp.rhs = rhs;
    if (lhs) {
        e->line = lhs->line;
        e->col = lhs->col;
    }
    return e;
}

/* 判断 pos 处是否是 lambda 的箭头 "->"（lexer 把两个字符拆成两个 token） */
static int arrow_at(const Parser *ps, int pos) {
    return tok_is(ps, pos, "-") && tok_is(ps, pos + 1, ">");
}

/* 前瞻：当前位置是否以 lambda 表达式开头。括号要配平，避免把 (a+b) 当形参表。 */
static int lambda_ahead(const Parser *ps) {
    if (ps->stop_at_arrow) return 0;
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        arrow_at(ps, ps->pos + 1)) {
        return 1;
    }
    if (!cur_is(ps, "(")) return 0;
    int depth = 0;
    for (int i = ps->pos; i < ps->n; i++) {
        if (ps->t[i].kind == TK_EOF) break;
        if (strcmp(ps->t[i].text, "(") == 0) {
            depth++;
        } else if (strcmp(ps->t[i].text, ")") == 0) {
            depth--;
            if (depth == 0) return arrow_at(ps, i + 1);
        }
    }
    return 0;
}

static int lambda_add_param(AstExpr *e, char *name, AstTypeRef type) {
    int n = e->u.lambda.param_count;
    char **names = realloc(e->u.lambda.param_names, (size_t)(n + 1) * sizeof(*names));
    if (!names) return -1;
    e->u.lambda.param_names = names;
    AstTypeRef *types = realloc(e->u.lambda.param_types,
                                (size_t)(n + 1) * sizeof(*types));
    if (!types) return -1;
    e->u.lambda.param_types = types;
    e->u.lambda.param_names[n] = name;
    e->u.lambda.param_types[n] = type;
    e->u.lambda.param_count = n + 1;
    return 0;
}

/* (x, y) -> expr / x -> { ... }：形参类型可省略，由 sema 按目标接口补全。 */
static AstExpr *parse_lambda(Parser *ps) {
    const Token *start = cur_tok(ps);
    AstExpr *e = new_node(AST_EX_LAMBDA);
    if (!e) { fail(ps, "out of memory"); return NULL; }
    mark_pos(e, start);
    e->u.lambda.iface = ast_ty_builtin(AST_TY_VOID);
    e->u.lambda.ret_type = ast_ty_builtin(AST_TY_VOID);

    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        arrow_at(ps, ps->pos + 1)) {
        char *name = dup_text(ps->t[ps->pos].text);
        if (!name) { fail(ps, "out of memory"); return NULL; }
        if (lambda_add_param(e, name, ast_ty_builtin(AST_TY_VOID)) != 0) {
            free(name);
            fail(ps, "out of memory");
            return NULL;
        }
        ps->pos += 3; /* name - > */
    } else {
        expect(ps, "(");
        while (!ps->failed && !cur_is(ps, ")")) {
            int save = ps->pos;
            skip_annotations(ps);
            while (cur_is(ps, "final")) {
                ps->pos++;
                skip_annotations(ps);
            }
            AstTypeRef ty = ast_ty_builtin(AST_TY_VOID);
            int typed = 0;
            if (parse_type(ps, &ty)) {
                if (accept_ellipsis(ps)) {
                    ty = type_as_array1(ty);
                    typed = ty.kind != AST_TY_VOID;
                } else if (ty.kind != AST_TY_VOID && ps->pos < ps->n &&
                           ps->t[ps->pos].kind == TK_IDENT) {
                    typed = 1;
                } else {
                    ps->pos = save;
                }
            } else {
                ps->pos = save;
            }
            if (!typed) {
                if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                    fail(ps, "expected lambda parameter name");
                    return NULL;
                }
                ty = ast_ty_builtin(AST_TY_VOID);
            } else {
                e->u.lambda.explicit_params = 1;
            }
            char *name = dup_text(ps->t[ps->pos].text);
            if (!name) { fail(ps, "out of memory"); return NULL; }
            ps->pos++;
            if (lambda_add_param(e, name, ty) != 0) {
                free(name);
                fail(ps, "out of memory");
                return NULL;
            }
            if (!accept(ps, ",")) break;
        }
        if (ps->failed) return NULL;
        expect(ps, ")");
        if (!accept(ps, "-") || !accept(ps, ">")) {
            fail(ps, "expected '->' after lambda parameters");
            return NULL;
        }
    }

    if (cur_is(ps, "{")) {
        AstBlock body = parse_block(ps);
        if (ps->failed) {
            free(body.items);
            return NULL;
        }
        e->u.lambda.body_items = body.items;
        e->u.lambda.body_count = body.count;
    } else {
        AstExpr *value = parse_expr(ps);
        if (!value) return NULL;
        AstStmt *ret = calloc(1, sizeof(*ret));
        if (!ret) { fail(ps, "out of memory"); return NULL; }
        ret->kind = AST_ST_RETURN;
        ret->line = value->line;
        ret->col = value->col;
        ret->expr = value;
        e->u.lambda.body_items = ret;
        e->u.lambda.body_count = 1;
        e->u.lambda.expr_body = 1;
    }
    /* 目标类型转换 lambda：(Type) x -> ... 由 cast 外层包裹，这里不变 */
    (void)start;
    return e;
}

static AstExpr *parse_primary(Parser *ps) {
    if (ps->failed) return NULL;
    if (lambda_ahead(ps)) return parse_lambda(ps);
    const Token *t = cur_tok(ps);
    if (cur_is(ps, "new")) {
        ps->pos++;
        skip_annotations(ps);
        /* Java 允许构造器显式类型实参：new <T> Foo(...) */
        if (cur_is(ps, "<")) skip_angle_tokens(ps);
        AstTypeRef base = ast_ty_builtin(AST_TY_VOID);
        char *cls_name = NULL;
        char *cls_targs = NULL;
        if (accept(ps, "int")) base = ast_ty_builtin(AST_TY_INT);
        else if (accept(ps, "long")) base = ast_ty_builtin(AST_TY_LONG);
        else if (accept(ps, "float")) base = ast_ty_builtin(AST_TY_FLOAT);
        else if (accept(ps, "double")) base = ast_ty_builtin(AST_TY_DOUBLE);
        else if (accept(ps, "byte")) base = ast_ty_builtin(AST_TY_BYTE);
        else if (accept(ps, "char")) base = ast_ty_builtin(AST_TY_CHAR);
        else if (accept(ps, "short")) base = ast_ty_builtin(AST_TY_SHORT);
        else if (accept(ps, "boolean")) base = ast_ty_builtin(AST_TY_BOOL);
        else if (cur_is(ps, "String")) {
            cls_name = dup_text("String");
            base = ast_ty_builtin(AST_TY_STRING);
            ps->pos++;
        } else if (cur_is(ps, "Object")) {
            cls_name = dup_text("Object");
            base = ast_ty_object("java/lang/Object");
            ps->pos++;
        } else {
            cls_name = parse_type_name_parts(ps, &cls_targs);
            if (!cls_name) {
                free(cls_targs);
                fail(ps, "array element type must be int, long, float, double, byte, char, short, String, Object, or a class");
                return NULL;
            }
            base = ast_ty_object(cls_name);
        }
        if (cur_is(ps, "[")) {
            free(cls_targs);
            cls_targs = NULL;
            AstExpr *sizes[3] = {NULL, NULL, NULL};
            int dims = 0;
            int saw_empty = 0;
            while (cur_is(ps, "[")) {
                ps->pos++;
                skip_annotations(ps);
                if (accept(ps, "]")) {
                    saw_empty = 1;
                    dims++;
                    if (dims > 3) {
                        fail(ps, "4D array creation not supported");
                        return NULL;
                    }
                    continue;
                }
                if (saw_empty) {
                    fail(ps, "cannot specify array dimension after empty dimension");
                    return NULL;
                }
                AstExpr *sz = parse_expr(ps);
                if (ps->failed) return NULL;
                if (!accept(ps, "]")) {
                    fail(ps, "expected ']' after array size");
                    return NULL;
                }
                if (dims < 3) sizes[dims] = sz;
                dims++;
                if (dims > 3) {
                    fail(ps, "4D array creation not supported");
                    return NULL;
                }
            }
            AstExpr *init = NULL;
            skip_annotations(ps);
            if (cur_is(ps, "{")) {
                init = parse_array_init(ps);
                if (ps->failed) return NULL;
            } else if (saw_empty && sizes[0] == NULL) {
                /* new int[] {} 可省略尺寸；new int[2][] / new int[2][][] 合法锯齿数组 */
                fail(ps, "array dimension missing");
                return NULL;
            }
            AstExpr *e = new_node(AST_EX_NEW_ARRAY);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, t);
            e->u.new_array.elem_type = base;
            e->u.new_array.size = sizes[0];
            e->u.new_array.size2 = sizes[1];
            e->u.new_array.size3 = sizes[2];
            e->u.new_array.init = init;
            e->u.new_array.dims = dims;
            return e;
        }
        if (cls_name && cur_is(ps, "(")) {
            AstExpr *e = new_node(AST_EX_NEW_OBJECT);
            if (!e) { free(cls_name); fail(ps, "out of memory"); return NULL; }
            mark_pos(e, t);
            e->ty = ast_ty_object(cls_name);
            e->u.new_object.cls = cls_name;
            e->u.new_object.type_args = cls_targs;
            cls_targs = NULL;
            if (parse_arg_list(ps, &e->u.new_object.args,
                               &e->u.new_object.arg_count) != 0) {
                return NULL;
            }
            skip_annotations(ps);
            if (cur_is(ps, "{")) {
                e->u.new_object.is_anonymous = 1;
                AstClass *ac = parse_anonymous_body(ps, cls_name);
                if (ps->failed) return NULL;
                if (ac && ac->name)
                    e->u.new_object.anon_name = dup_text(ac->name);
            }
            return e;
        }
        if (cls_name) free(cls_name);
        free(cls_targs);
        fail(ps, "expected '(' or '[' in creation expression");
        return NULL;
    }
    if (cur_is(ps, "switch")) return parse_switch_expr(ps);
    if (cur_is(ps, "null")) {
        AstExpr *e = new_node(AST_EX_NULL);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, cur_tok(ps));
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_LITERAL &&
        ps->t[ps->pos].text[0] == '\'') {
        AstExpr *e = new_node(AST_EX_CHAR);
        uint16_t char_value = 0;
        if (!e || decode_char_literal(ps->t[ps->pos].text, &char_value) != 0) {
            fail(ps, "invalid char literal");
            return NULL;
        }
        mark_pos(e, &ps->t[ps->pos]);
        e->u.int_value = char_value;
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_LITERAL &&
        ps->t[ps->pos].text[0] == '"') {
        AstExpr *e = new_node(AST_EX_STRING);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, &ps->t[ps->pos]);
        e->u.string = decode_string(ps->t[ps->pos].text);
        if (!e->u.string) { fail(ps, "out of memory"); return NULL; }
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_NUMBER) {
        const char *text = ps->t[ps->pos].text;
        size_t len = strlen(text);
        int is_long = 0;
        int is_float = 0;
        int is_double = 0;
        int hexish = len > 1 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
        int binish = len > 1 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B');
        int hex_float = 0;
        if (hexish) {
            for (size_t i = 0; i < len; i++) {
                if (text[i] == 'p' || text[i] == 'P') { hex_float = 1; break; }
            }
        }
        if (hexish && !hex_float) {
            if (len > 0 && (text[len - 1] == 'L' || text[len - 1] == 'l')) {
                is_long = 1;
                len--;
            }
        } else if (binish) {
            if (len > 0 && (text[len - 1] == 'L' || text[len - 1] == 'l')) {
                is_long = 1;
                len--;
            }
        } else if (len > 0 && (text[len - 1] == 'f' || text[len - 1] == 'F')) {
            is_float = 1;
            len--;
        } else if (len > 0 && (text[len - 1] == 'd' || text[len - 1] == 'D')) {
            is_double = 1;
            len--;
        } else if (len > 0 && (text[len - 1] == 'L' || text[len - 1] == 'l')) {
            is_long = 1;
            len--;
        } else {
            for (size_t i = 0; i < len; i++) {
                if (text[i] == '.' || text[i] == 'e' || text[i] == 'E' ||
                    text[i] == 'p' || text[i] == 'P') {
                    is_double = 1;
                    break;
                }
            }
        }
        if (len == 0 || len >= 120) {
            fail(ps, (is_float || is_double) ? "invalid floating literal"
                                             : "invalid integer literal");
            return NULL;
        }
        char buf[128];
        size_t bat = 0;
        for (size_t i = 0; i < len && bat + 1 < sizeof(buf); i++) {
            if (text[i] != '_') buf[bat++] = text[i];
        }
        buf[bat] = 0;
        if (is_float) {
            char *endp = NULL;
            float fv = strtof(buf, &endp);
            if (endp == buf || *endp != '\0') {
                fail(ps, "invalid float literal");
                return NULL;
            }
            AstExpr *e = new_node(AST_EX_FLOAT);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, &ps->t[ps->pos]);
            e->u.float_value = fv;
            ps->pos++;
            return e;
        }
        if (is_double) {
            char *endp = NULL;
            double dv = strtod(buf, &endp);
            if (endp == buf || *endp != '\0') {
                fail(ps, "invalid double literal");
                return NULL;
            }
            AstExpr *e = new_node(AST_EX_DOUBLE);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, &ps->t[ps->pos]);
            e->u.double_value = dv;
            ps->pos++;
            return e;
        }
        int ok = 0;
        int64_t v = parse_integer_literal(buf, is_long, &ok);
        if (!ok) {
            fail(ps, "invalid integer literal");
            return NULL;
        }
        if (is_long) {
            AstExpr *e = new_node(AST_EX_LONG);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, &ps->t[ps->pos]);
            e->u.long_value = v;
            ps->pos++;
            return e;
        }
        if (v < (long long)INT32_MIN || v > (long long)UINT32_MAX) {
            fail(ps, "integer literal too large for int; use L suffix for long");
            return NULL;
        }
        AstExpr *e = new_node(AST_EX_INT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, &ps->t[ps->pos]);
        if (v > INT32_MAX) e->u.int_value = (int32_t)(uint32_t)v;
        else e->u.int_value = (int32_t)v;
        ps->pos++;
        return e;
    }
    if (cur_is(ps, "true") || cur_is(ps, "false")) {
        AstExpr *e = new_node(AST_EX_BOOL);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, cur_tok(ps));
        e->u.int_value = cur_is(ps, "true") ? 1 : 0;
        ps->pos++;
        return e;
    }
    if (cur_is(ps, "{")) return parse_array_init(ps);
    if (cur_is(ps, "super")) {
        /* super.m()/super.f 的接收者：以父类类型看待的 this；也支持 super::m。 */
        if (!tok_is(ps, ps->pos + 1, ".") && !tok_is(ps, ps->pos + 1, ":")) {
            fail(ps, "super must be followed by '.'");
            return NULL;
        }
        AstExpr *e = new_node(AST_EX_SUPER);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, cur_tok(ps));
        ps->pos++;
        return e;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        const char *name = ps->t[ps->pos].text;
        const Token *id = &ps->t[ps->pos];

        if (tok_is(ps, ps->pos + 1, "(")) {
            ps->pos += 1;                  /* 名字；'(' 留给 parse_arg_list */
            AstExpr *e = new_node(AST_EX_CALL);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, id);
            e->u.call.owner = NULL;
            e->u.call.name = dup_text(name);
            e->u.call.desc = NULL;
            e->u.call.receiver = NULL;
            if (!e->u.call.name) { fail(ps, "out of memory"); return NULL; }
            if (parse_arg_list(ps, &e->u.call.args, &e->u.call.arg_count) != 0) {
                return NULL;
            }
            return e;
        }

        AstExpr *e = new_node(AST_EX_NAME);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, id);
        e->u.name.name = dup_text(name);
        e->u.name.is_field = 0;
        if (!e->u.name.name) { fail(ps, "out of memory"); return NULL; }
        ps->pos++;
        return e;
    }
    fail(ps, "expected expression");
    return NULL;
}

static int expr_dotted_name(AstExpr *e, char **out) {
    if (!e) return 0;
    if (e->kind == AST_EX_NAME && e->u.name.name) {
        *out = dup_text(e->u.name.name);
        return *out != NULL;
    }
    if (e->kind == AST_EX_FIELD && e->u.field.name) {
        char *base = NULL;
        if (!expr_dotted_name(e->u.field.object, &base)) return 0;
        size_t need = strlen(base) + strlen(e->u.field.name) + 2;
        char *buf = malloc(need);
        if (!buf) { free(base); return 0; }
        snprintf(buf, need, "%s.%s", base, e->u.field.name);
        free(base);
        *out = buf;
        return 1;
    }
    return 0;
}

/* 后缀：a[i] 取元素、a.length 取长度，可叠加（a[i] 的结果不能再取下标，
   类型检查留给 codegen） */
/* 泛型类型上的方法引用/数组构造器引用：
   Type<X>::m / Type<X>::new / Type<?>[]::new / Type<?>[][]::new */
static AstExpr *parse_postfix_generic_member_ref(Parser *ps, AstExpr *e) {
    if (!cur_is(ps, "<")) return NULL;
    int save = ps->pos;
    if (!skip_angle_tokens(ps)) { ps->pos = save; return NULL; }
    int dims = 0;
    while (cur_is(ps, "[") && tok_is(ps, ps->pos + 1, "]")) {
        ps->pos += 2;
        dims++;
    }
    if (!(cur_is(ps, ":") && tok_is(ps, ps->pos + 1, ":"))) {
        ps->pos = save;
        return NULL;
    }
    char *tname = NULL;
    if (!expr_dotted_name(e, &tname)) {
        ps->pos = save;
        return NULL;
    }
    ps->pos += 2; /* :: */
    if (cur_is(ps, "<")) skip_angle_tokens(ps);
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
        free(tname);
        fail(ps, "expected method name after '::'");
        return NULL;
    }
    char *full = tname;
    if (dims > 0) {
        size_t len = strlen(tname) + (size_t)dims * 2 + 1;
        full = malloc(len);
        if (!full) { free(tname); fail(ps, "out of memory"); return NULL; }
        strcpy(full, tname);
        for (int d = 0; d < dims; d++) strcat(full, "[]");
        free(tname);
    }
    AstExpr *n = new_node(AST_EX_METHOD_REF);
    if (!n) { free(full); fail(ps, "out of memory"); return NULL; }
    n->line = e->line;
    n->col = e->col;
    n->u.method_ref.is_type = 1;
    n->u.method_ref.type_name = full;
    n->u.method_ref.name = dup_text(ps->t[ps->pos].text);
    if (!n->u.method_ref.name) { fail(ps, "out of memory"); return NULL; }
    n->u.method_ref.is_ctor = !strcmp(n->u.method_ref.name, "new");
    ps->pos++;
    return n;
}

static AstExpr *parse_postfix_from(Parser *ps, AstExpr *e) {
    while (!ps->failed && e) {
        /* 泛型类型上的方法引用：Type<X>::m / Type<X>::new / Type<?>[]::new */
        if (cur_is(ps, "<")) {
            AstExpr *ref = parse_postfix_generic_member_ref(ps, e);
            if (ps->failed) return NULL;
            if (ref) { e = ref; continue; }
        }
        if (incdec_pair_at(ps, ps->pos, '+') ||
            incdec_pair_at(ps, ps->pos, '-')) {
            const Token *op_tok = cur_tok(ps);
            int delta = ps->t[ps->pos].text[0] == '+' ? 1 : -1;
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_INCDEC);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            mark_pos(n, op_tok);
            n->u.incdec.operand = e;
            n->u.incdec.delta = delta;
            n->u.incdec.prefix = 0;
            e = n;
            break;
        }
        if (cur_is(ps, ":") && tok_is(ps, ps->pos + 1, ":")) {
            /* Type::m / expr::m / Type::new（JLS 15.13） */
            ps->pos += 2;
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected method name after '::'");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_METHOD_REF);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            if (e->kind == AST_EX_NAME && e->u.name.name) {
                /* 先当作类型名；sema 若发现它是局部/字段，会改按接收者处理 */
                n->u.method_ref.is_type = 1;
                n->u.method_ref.type_name = dup_text(e->u.name.name);
                if (!n->u.method_ref.type_name) {
                    fail(ps, "out of memory");
                    return NULL;
                }
            } else {
                n->u.method_ref.is_type = 0;
                n->u.method_ref.receiver = e;
            }
            n->u.method_ref.name = dup_text(ps->t[ps->pos].text);
            if (!n->u.method_ref.name) { fail(ps, "out of memory"); return NULL; }
            n->u.method_ref.is_ctor =
                strcmp(n->u.method_ref.name, "new") == 0;
            ps->pos++;
            e = n;
        } else if (e->kind == AST_EX_NAME && e->u.name.name &&
                   cur_is(ps, "[") && tok_is(ps, ps->pos + 1, "]")) {
            /* Type[]…[].class 必须先于 a[i]：空括号维是类字面量，不是下标 */
            int dims = 0;
            int save = ps->pos;
            while (cur_is(ps, "[") && tok_is(ps, ps->pos + 1, "]")) {
                ps->pos += 2;
                dims++;
                if (dims > 3) {
                    fail(ps, "4D array class literal not supported");
                    return NULL;
                }
            }
            if (cur_is(ps, ":") && tok_is(ps, ps->pos + 1, ":")) {
                /* 数组构造器方法引用：Type[]::new */
                ps->pos += 2;
                if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                    fail(ps, "expected method name after '::'");
                    return NULL;
                }
                size_t len = strlen(e->u.name.name) + (size_t)dims * 2 + 1;
                char *buf = malloc(len);
                if (!buf) { fail(ps, "out of memory"); return NULL; }
                strcpy(buf, e->u.name.name);
                for (int d = 0; d < dims; d++) strcat(buf, "[]");
                AstExpr *n = new_node(AST_EX_METHOD_REF);
                if (!n) { free(buf); fail(ps, "out of memory"); return NULL; }
                n->line = e->line;
                n->col = e->col;
                n->u.method_ref.is_type = 1;
                n->u.method_ref.type_name = buf;
                n->u.method_ref.name = dup_text(ps->t[ps->pos].text);
                if (!n->u.method_ref.name) { fail(ps, "out of memory"); return NULL; }
                n->u.method_ref.is_ctor = !strcmp(n->u.method_ref.name, "new");
                ps->pos++;
                e = n;
            } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "class") &&
                !tok_is(ps, ps->pos + 2, "(")) {
                const Token *dot = &ps->t[ps->pos];
                ps->pos += 2;
                AstExpr *n = new_node(AST_EX_CLASS_LIT);
                if (!n) { fail(ps, "out of memory"); return NULL; }
                mark_pos(n, dot);
                {
                    size_t len = strlen(e->u.name.name) + (size_t)dims * 2 + 1;
                    char *buf = malloc(len);
                    if (!buf) { fail(ps, "out of memory"); return NULL; }
                    strcpy(buf, e->u.name.name);
                    for (int d = 0; d < dims; d++) strcat(buf, "[]");
                    n->u.class_lit.binary_name = buf;
                }
                n->ty = ast_ty_object("java/lang/Class");
                e = n;
            } else {
                ps->pos = save;
                /* 不是类字面量则走普通 a[i]；下面 accept "[" */
                AstExpr *index = NULL;
                if (!accept(ps, "[")) {
                    fail(ps, "expected '['");
                    return NULL;
                }
                index = parse_expr(ps);
                if (ps->failed) return NULL;
                if (!accept(ps, "]")) {
                    fail(ps, "expected ']'");
                    return NULL;
                }
                AstExpr *n = new_node(AST_EX_ARRAY_LOAD);
                if (!n) { fail(ps, "out of memory"); return NULL; }
                n->line = e->line;
                n->col = e->col;
                n->u.at.array = e;
                n->u.at.index = index;
                e = n;
            }
        } else if (accept(ps, "[")) {
            AstExpr *index = parse_expr(ps);
            if (ps->failed) return NULL;
            if (!accept(ps, "]")) {
                fail(ps, "expected ']'");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_ARRAY_LOAD);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.at.array = e;
            n->u.at.index = index;
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "length") &&
                   !tok_is(ps, ps->pos + 2, "(")) {
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_ARRAY_LENGTH);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.operand = e;
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "super") &&
                   tok_is(ps, ps->pos + 2, ":") &&
                   tok_is(ps, ps->pos + 3, ":")) {
            /* I.super::m：接口默认方法的 super 方法引用（JLS 15.13）。 */
            if (e->kind != AST_EX_NAME || !e->u.name.name) {
                fail(ps, "not an enclosing class");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_IFACE_SUPER);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.iface_super = dup_text(e->u.name.name);
            if (!n->u.iface_super) { fail(ps, "out of memory"); return NULL; }
            ps->pos += 2; /* '.' 'super'，'::' 留给下一轮构造 METHOD_REF */
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "super") &&
                   tok_is(ps, ps->pos + 2, ".")) {
            /* I.super.m(...)：显式调用直接父接口的默认方法（JLS 15.12.1）。
               只吃掉「. super」，把最后一个 '.' 留给下一轮，让普通的
               「.name(...)」分支去构造调用——这样 super 只是接收者。 */
            if (e->kind != AST_EX_NAME || !e->u.name.name) {
                fail(ps, "not an enclosing class");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_IFACE_SUPER);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            /* 诊断要指向接口名（javac 也报在 I 上），不是 '.' */
            n->line = e->line;
            n->col = e->col;
            n->u.iface_super = dup_text(e->u.name.name);
            if (!n->u.iface_super) { fail(ps, "out of memory"); return NULL; }
            ps->pos += 2;                  /* '.' 'super' */
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "<")) {
            /* 显式类型实参调用：obj.<T>m(...) / Type.<T>m(...) */
            int save = ps->pos;
            ps->pos += 1; /* '.'，随后从 '<' 解析类型实参文本 */
            char *targs = parse_type_args_text(ps);
            if (targs && ps->pos < ps->n &&
                ps->t[ps->pos].kind == TK_IDENT &&
                tok_is(ps, ps->pos + 1, "(")) {
                const char *mname = ps->t[ps->pos].text;
                const Token *id = &ps->t[ps->pos];
                ps->pos++;
                AstExpr *n = new_node(AST_EX_CALL);
                if (!n) { free(targs); fail(ps, "out of memory"); return NULL; }
                mark_pos(n, id);
                n->u.call.receiver = e;
                n->u.call.owner = NULL;
                n->u.call.name = dup_text(mname);
                n->u.call.type_args = targs;
                if (!n->u.call.name) { fail(ps, "out of memory"); return NULL; }
                if (parse_arg_list(ps, &n->u.call.args, &n->u.call.arg_count) != 0)
                    return NULL;
                e = n;
            } else {
                free(targs);
                ps->pos = save;
                fail(ps, "expected method call after explicit type arguments");
                return NULL;
            }
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "new")) {
            /* 限定内部类创建：outer.new Inner(args) */
            ps->pos += 2;
            skip_annotations(ps);
            char *inner = parse_type_name_raw(ps);
            if (!inner) { fail(ps, "expected class name after '.new'"); return NULL; }
            AstExpr *n = new_node(AST_EX_NEW_OBJECT);
            if (!n) { free(inner); fail(ps, "out of memory"); return NULL; }
            mark_pos(n, &ps->t[ps->pos - 1]);
            n->u.new_object.cls = inner;
            n->u.new_object.qualifier = e;
            n->ty = ast_ty_object(inner);
            if (parse_arg_list(ps, &n->u.new_object.args,
                               &n->u.new_object.arg_count) != 0)
                return NULL;
            skip_annotations(ps);
            if (cur_is(ps, "{")) {
                n->u.new_object.is_anonymous = 1;
                AstClass *ac = parse_anonymous_body(ps, inner);
                if (ps->failed) return NULL;
                if (ac && ac->name)
                    n->u.new_object.anon_name = dup_text(ac->name);
            }
            e = n;
        } else if (cur_is(ps, ".") &&
                   ps->pos + 1 < ps->n && ps->t[ps->pos + 1].kind == TK_IDENT &&
                   tok_is(ps, ps->pos + 2, "(")) {
            const char *mname = ps->t[ps->pos + 1].text;
            const Token *dot_id = &ps->t[ps->pos + 1];
            ps->pos += 2;                  /* '.' 与名字；'(' 留给 parse_arg_list */
            AstExpr *n = new_node(AST_EX_CALL);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            mark_pos(n, dot_id);
            n->u.call.receiver = e;
            n->u.call.owner = NULL;
            n->u.call.name = dup_text(mname);
            n->u.call.desc = NULL;
            if (!n->u.call.name) { fail(ps, "out of memory"); return NULL; }
            if (parse_arg_list(ps, &n->u.call.args, &n->u.call.arg_count) != 0) {
                return NULL;
            }
            e = n;
        } else if (cur_is(ps, ".") && tok_is(ps, ps->pos + 1, "class") &&
                   !tok_is(ps, ps->pos + 2, "(")) {
            /* Type.class / Map.Entry.class / int.class / void.class */
            char *q = NULL;
            if (!expr_dotted_name(e, &q)) {
                fail(ps, "class literal requires a type name");
                return NULL;
            }
            const Token *dot = &ps->t[ps->pos];
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_CLASS_LIT);
            if (!n) { free(q); fail(ps, "out of memory"); return NULL; }
            mark_pos(n, dot);
            n->u.class_lit.binary_name = q;
            n->ty = ast_ty_object("java/lang/Class");
            e = n;
        } else if (cur_is(ps, ".") &&
                   ps->pos + 1 < ps->n && ps->t[ps->pos + 1].kind == TK_IDENT &&
                   !tok_is(ps, ps->pos + 2, "(")) {
            const char *fname = ps->t[ps->pos + 1].text;
            ps->pos += 2;
            AstExpr *n = new_node(AST_EX_FIELD);
            if (!n) { fail(ps, "out of memory"); return NULL; }
            n->line = e->line;
            n->col = e->col;
            n->u.field.object = e;
            n->u.field.name = dup_text(fname);
            if (!n->u.field.name) { fail(ps, "out of memory"); return NULL; }
            e = n;
        } else {
            break;
        }
    }
    return e;
}

static AstExpr *parse_postfix(Parser *ps) {
    return parse_postfix_from(ps, parse_primary(ps));
}

static AstExpr *parse_unary(Parser *ps) {
    if (ps->failed) return NULL;
    if (lambda_ahead(ps)) return parse_lambda(ps);
    const Token *t = cur_tok(ps);
    if (incdec_pair_at(ps, ps->pos, '+') ||
        incdec_pair_at(ps, ps->pos, '-')) {
        int delta = ps->t[ps->pos].text[0] == '+' ? 1 : -1;
        ps->pos += 2;
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_INCDEC);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.incdec.operand = operand;
        e->u.incdec.delta = delta;
        e->u.incdec.prefix = 1;
        return e;
    }
    if (accept(ps, "-")) {
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_NEG);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "~")) {
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_BITNOT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "!")) {
        AstExpr *operand = parse_unary(ps);
        if (!operand) return NULL;
        AstExpr *e = new_node(AST_EX_NOT);
        if (!e) { fail(ps, "out of memory"); return NULL; }
        mark_pos(e, t);
        e->u.operand = operand;
        return e;
    }
    if (accept(ps, "+")) return parse_unary(ps);
    if (accept(ps, "(")) {
        /* 基本类型强转：(boolean) / (int) / (long) / (float) / (double) 等 */
        if ((cur_is(ps, "boolean") || cur_is(ps, "byte") ||
             cur_is(ps, "short") || cur_is(ps, "char") ||
             cur_is(ps, "int") || cur_is(ps, "long") ||
             cur_is(ps, "float") || cur_is(ps, "double")) &&
            tok_is(ps, ps->pos + 1, ")")) {
            const char *tname = ps->t[ps->pos].text;
            ps->pos++;
            if (!accept(ps, ")")) {
                fail(ps, "expected ')' after cast type");
                return NULL;
            }
            AstExpr *operand = parse_unary(ps);
            if (!operand) return NULL;
            AstExpr *e = new_node(AST_EX_CAST);
            if (!e) { fail(ps, "out of memory"); return NULL; }
            mark_pos(e, t);
            e->u.typeop.type_name = dup_text(tname);
            if (!e->u.typeop.type_name) { fail(ps, "out of memory"); return NULL; }
            e->u.typeop.operand = operand;
            return e;
        }
        /* 引用 / 数组强转：(Foo) / (int[]) / (String[][]) */
        {
            int save = ps->pos;
            char *targs = NULL;
            char *tname = try_parse_typeop_type(ps, &targs);
            if (tname && accept(ps, ")")) {
                AstExpr *operand = parse_unary(ps);
                if (!operand) {
                    free(tname);
                    free(targs);
                    return NULL;
                }
                AstExpr *e = new_node(AST_EX_CAST);
                if (!e) {
                    free(tname);
                    free(targs);
                    fail(ps, "out of memory");
                    return NULL;
                }
                mark_pos(e, t);
                e->u.typeop.type_name = tname;
                e->u.typeop.type_args = targs;
                e->u.typeop.operand = operand;
                return e;
            }
            free(targs);
            free(tname);
            ps->pos = save;
        }
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return NULL;
        expect(ps, ")");
        if (ps->failed) return NULL;
        /* (expr).field / ((Type) x).m() / (expr)[i]：括号表达式后继续走后缀链 */
        return parse_postfix_from(ps, e);
    }
    return parse_postfix(ps);
}

static AstExpr *parse_mul(Parser *ps) {
    AstExpr *e = parse_unary(ps);
    while (!ps->failed) {
        AstBinOp op;
        if (accept(ps, "*")) op = AST_OP_MUL;
        else if (accept(ps, "/")) op = AST_OP_DIV;
        else if (accept(ps, "%")) op = AST_OP_REM;
        else break;
        AstExpr *rhs = parse_unary(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_add(Parser *ps) {
    AstExpr *e = parse_mul(ps);
    while (!ps->failed) {
        if (ps->stop_at_arrow && arrow_at(ps, ps->pos)) break;
        AstBinOp op;
        if (accept(ps, "+")) op = AST_OP_ADD;
        else if (accept(ps, "-")) op = AST_OP_SUB;
        else break;
        AstExpr *rhs = parse_mul(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_shift(Parser *ps) {
    AstExpr *e = parse_add(ps);
    while (!ps->failed) {
        AstBinOp op;
        if (accept3(ps, ">", ">", ">")) op = AST_OP_USHR;
        else if (accept2(ps, "<", "<")) op = AST_OP_SHL;
        else if (accept2(ps, ">", ">")) op = AST_OP_SHR;
        else break;
        AstExpr *rhs = parse_add(ps);
        if (!rhs) return NULL;
        e = make_bin(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_cmp(Parser *ps) {
    AstExpr *e = parse_shift(ps);
    while (!ps->failed) {
        if (cur_is(ps, "instanceof")) {
            const Token *kw = cur_tok(ps);
            ps->pos++;
            skip_annotations(ps);
            if (cur_is(ps, "final")) ps->pos++;
            char *tname = try_parse_typeop_type(ps, NULL);
            if (!tname) {
                fail(ps, "expected type after instanceof");
                return NULL;
            }
            AstExpr *n = new_node(AST_EX_INSTANCEOF);
            if (!n) {
                free(tname);
                fail(ps, "out of memory");
                return NULL;
            }
            mark_pos(n, kw);
            n->u.typeop.operand = e;
            n->u.typeop.type_name = tname;
            /* Java 16+ 模式绑定：obj instanceof Type var */
            if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
                !tok_is(ps, ps->pos, "instanceof")) {
                n->u.typeop.pattern_name = dup_text(ps->t[ps->pos].text);
                if (!n->u.typeop.pattern_name) { fail(ps, "out of memory"); return NULL; }
                ps->pos++;
            }
            e = n;
            continue;
        }
        AstCmpOp op;
        if (accept2(ps, "<", "=")) op = AST_CMP_LE;
        else if (accept2(ps, ">", "=")) op = AST_CMP_GE;
        else if (accept2(ps, "=", "=")) op = AST_CMP_EQ;
        else if (accept2(ps, "!", "=")) op = AST_CMP_NE;
        else if (accept(ps, "<")) op = AST_CMP_LT;
        else if (accept(ps, ">")) op = AST_CMP_GT;
        else break;
        AstExpr *rhs = parse_shift(ps);
        if (!rhs) return NULL;
        e = make_cmp(op, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

/* 单字符 & / |，且不把 && / || 吃掉 */
static int accept_single_amp(Parser *ps) {
    if (!tok_is(ps, ps->pos, "&") || tok_is(ps, ps->pos + 1, "&")) return 0;
    ps->pos++;
    return 1;
}

static int accept_single_bar(Parser *ps) {
    if (!tok_is(ps, ps->pos, "|") || tok_is(ps, ps->pos + 1, "|")) return 0;
    ps->pos++;
    return 1;
}

static AstExpr *parse_bitand(Parser *ps) {
    AstExpr *e = parse_cmp(ps);
    while (!ps->failed) {
        if (!accept_single_amp(ps)) break;
        AstExpr *rhs = parse_cmp(ps);
        if (!rhs) return NULL;
        e = make_bin(AST_OP_AND, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_bitxor(Parser *ps) {
    AstExpr *e = parse_bitand(ps);
    while (!ps->failed) {
        if (!accept(ps, "^")) break;
        AstExpr *rhs = parse_bitand(ps);
        if (!rhs) return NULL;
        e = make_bin(AST_OP_XOR, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_bitor(Parser *ps) {
    AstExpr *e = parse_bitxor(ps);
    while (!ps->failed) {
        if (!accept_single_bar(ps)) break;
        AstExpr *rhs = parse_bitxor(ps);
        if (!rhs) return NULL;
        e = make_bin(AST_OP_OR, e, rhs);
        if (!e) { fail(ps, "out of memory"); return NULL; }
    }
    return e;
}

static AstExpr *parse_logic_and(Parser *ps) {
    AstExpr *e = parse_bitor(ps);
    while (!ps->failed) {
        AstLogicOp op;
        if (accept2(ps, "&", "&")) op = AST_LOGI_AND;
        else break;
        AstExpr *rhs = parse_bitor(ps);
        if (!rhs) return NULL;
        AstExpr *n = new_node(AST_EX_LOGIC);
        if (!n) { fail(ps, "out of memory"); return NULL; }
        if (e) {
            n->line = e->line;
            n->col = e->col;
        }
        n->u.logic.op = op;
        n->u.logic.lhs = e;
        n->u.logic.rhs = rhs;
        e = n;
    }
    return e;
}

static AstExpr *parse_logic_or(Parser *ps) {
    AstExpr *e = parse_logic_and(ps);
    while (!ps->failed) {
        AstLogicOp op;
        if (accept2(ps, "|", "|")) op = AST_LOGI_OR;
        else break;
        AstExpr *rhs = parse_logic_and(ps);
        if (!rhs) return NULL;
        AstExpr *n = new_node(AST_EX_LOGIC);
        if (!n) { fail(ps, "out of memory"); return NULL; }
        if (e) {
            n->line = e->line;
            n->col = e->col;
        }
        n->u.logic.op = op;
        n->u.logic.lhs = e;
        n->u.logic.rhs = rhs;
        e = n;
    }
    return e;
}

static AstExpr *parse_conditional(Parser *ps) {
    AstExpr *cond = parse_logic_or(ps);
    if (!cond || !cur_is(ps, "?")) return cond;

    const Token *q = cur_tok(ps);
    ps->pos++; /* '?' */
    AstExpr *then_expr = parse_expr(ps);
    if (!then_expr) return NULL;
    if (!accept(ps, ":")) {
        fail(ps, "expected ':' in conditional expression");
        return NULL;
    }
    AstExpr *else_expr = parse_conditional(ps);
    if (!else_expr) return NULL;

    AstExpr *e = new_node(AST_EX_COND);
    if (!e) {
        fail(ps, "out of memory");
        return NULL;
    }
    e->line = q->line;
    e->col = q->col;
    e->u.cond.cond = cond;
    e->u.cond.then_expr = then_expr;
    e->u.cond.else_expr = else_expr;
    return e;
}

/* 赋值表达式（JLS 15.26）：支持 = 与 +=/-=/.../>>>=，右结合。
   语句层的赋值语句仍由 parse_stmt 的专门分支处理；这里补上
   while ((line = r.readLine()) != null)、lambda 体、实参等内嵌赋值。 */
static AstExpr *parse_assignment(Parser *ps) {
    AstExpr *lhs = parse_conditional(ps);
    if (!lhs || ps->failed) return lhs;
    const Token *op_tok = cur_tok(ps);
    int compound = 0;
    AstBinOp op = AST_OP_ADD;
    if (accept(ps, "=")) {
        compound = 0;
    } else {
        int eq_pos = -1;
        if (!compound_op_at(ps, ps->pos, &op, &eq_pos)) return lhs;
        ps->pos = eq_pos + 1;
        compound = 1;
    }
    AstExpr *rhs = parse_assignment(ps);
    if (!rhs) return NULL;
    AstExpr *e = new_node(AST_EX_ASSIGN);
    if (!e) { fail(ps, "out of memory"); return NULL; }
    mark_pos(e, op_tok);
    e->u.assign.lhs = lhs;
    e->u.assign.rhs = rhs;
    e->u.assign.compound = compound;
    e->u.assign.op = op;
    return e;
}

static AstExpr *parse_expr(Parser *ps) {
    return parse_assignment(ps);
}

/* 数组初始化式：{ expr, { ... }, ... }（允许尾随逗号） */
static AstExpr *parse_array_init(Parser *ps) {
    const Token *t = cur_tok(ps);
    if (!accept(ps, "{")) {
        fail(ps, "expected '{' in array initializer");
        return NULL;
    }
    AstExpr *e = new_node(AST_EX_ARRAY_INIT);
    if (!e) { fail(ps, "out of memory"); return NULL; }
    mark_pos(e, t);
    int cap = 0;
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        AstExpr *item = NULL;
        if (cur_is(ps, "{")) item = parse_array_init(ps);
        else item = parse_expr(ps);
        if (ps->failed || !item) return NULL;
        if (e->u.array_init.count >= cap) {
            cap = cap ? cap * 2 : 4;
            AstExpr **tmp = realloc(e->u.array_init.items,
                                    (size_t)cap * sizeof(AstExpr *));
            if (!tmp) { fail(ps, "out of memory"); return NULL; }
            e->u.array_init.items = tmp;
        }
        e->u.array_init.items[e->u.array_init.count++] = item;
        if (!accept(ps, ",")) break;
    }
    expect(ps, "}");
    return ps->failed ? NULL : e;
}

/* System.out/err.print/println(...)：csgc 的语法糖，产出的字节码是标准的
   getstatic + invokevirtual（与 javac 一致），VM 侧没有特判。 */
static int at_println(Parser *ps) {
    if (!tok_is(ps, ps->pos, "System") || !tok_is(ps, ps->pos + 1, ".")) return 0;
    if (!tok_is(ps, ps->pos + 2, "out") && !tok_is(ps, ps->pos + 2, "err")) return 0;
    if (!tok_is(ps, ps->pos + 3, ".")) return 0;
    if (!tok_is(ps, ps->pos + 4, "println") && !tok_is(ps, ps->pos + 4, "print")) return 0;
    return tok_is(ps, ps->pos + 5, "(");
}

/* pos 处是否是局部变量声明的类型开头（基本类型 / 已知引用类型）。
   与 parse_stmt 里的声明判定同一套规则，供可选的 final 前缀预读。 */
static int local_type_ahead(Parser *ps, int pos) {
    if (pos >= ps->n || ps->t[pos].kind != TK_IDENT) return 0;
    const char *w = ps->t[pos].text;
    if (!strcmp(w, "class") || !strcmp(w, "interface") || !strcmp(w, "enum") ||
        !strcmp(w, "record") || !strcmp(w, "return") || !strcmp(w, "throw") ||
        !strcmp(w, "yield") || !strcmp(w, "new") || !strcmp(w, "if") ||
        !strcmp(w, "for") || !strcmp(w, "while") || !strcmp(w, "switch") ||
        !strcmp(w, "try") || !strcmp(w, "catch") || !strcmp(w, "finally") ||
        !strcmp(w, "break") || !strcmp(w, "continue") || !strcmp(w, "assert") ||
        !strcmp(w, "this") || !strcmp(w, "super") || !strcmp(w, "do") ||
        !strcmp(w, "else") || !strcmp(w, "synchronized") || !strcmp(w, "case") ||
        !strcmp(w, "default"))
        return 0;
    /* 用解析器副本做无副作用预读：类型 + 变量名（后随 '=' / ';' / ',' 等） */
    Parser look = *ps;
    look.pos = pos;
    look.silent = 1;
    AstTypeRef ty;
    if (!parse_type(&look, &ty)) return 0;
    if (ty.kind == AST_TY_VOID && look.pos >= look.n) return 0;
    if (look.pos >= look.n || look.t[look.pos].kind != TK_IDENT) return 0;
    /* outer.new Inner2()：外层限定创建不是局部变量声明（变量名后不会紧跟 '('） */
    if (tok_is(&look, look.pos + 1, "(")) return 0;
    const char *v = look.t[look.pos].text;
    if (!strcmp(v, "extends") || !strcmp(v, "implements") || !strcmp(v, "permits"))
        return 0;
    return 1;
}

/* 局部变量声明语句：支持注解/final、泛型/var、可选初始化、多声明符与 C 风格数组 */
static void parse_local_decl_stmt(Parser *ps, AstStmt *out, int is_final) {
    AstTypeRef base;
    if (!parse_type(ps, &base)) {
        fail(ps, "expected variable type");
        return;
    }
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
        fail(ps, "expected variable name");
        return;
    }
    AstStmt *decls = NULL;
    int dcount = 0;
    int dcap = 0;
    for (;;) {
        const Token *nt = cur_tok(ps);
        const char *vname = nt->text;
        ps->pos++;
        AstTypeRef vty = base;
        int post_dims = 0;
        while (cur_is(ps, "[")) {
            int save = ps->pos;
            ps->pos++;
            skip_annotations(ps);
            if (!accept(ps, "]")) { ps->pos = save; break; }
            post_dims++;
        }
        if (post_dims > 0) vty = type_with_dims(base, post_dims);
        AstExpr *init = NULL;
        if (accept(ps, "=")) {
            if (cur_is(ps, "{")) init = parse_array_init(ps);
            else init = parse_expr(ps);
            if (ps->failed || !init) return;
        }
        if (dcount >= dcap) {
            dcap = dcap ? dcap * 2 : 2;
            AstStmt *tmp = realloc(decls, (size_t)dcap * sizeof(AstStmt));
            if (!tmp) { free(decls); fail(ps, "out of memory"); return; }
            decls = tmp;
        }
        AstStmt *d = &decls[dcount++];
        memset(d, 0, sizeof(*d));
        d->kind = AST_ST_DECL;
        d->line = nt->line;
        d->col = nt->col;
        d->type = vty;
        d->is_final = is_final;
        d->name = dup_text(vname);
        d->expr = init;
        if (!d->name) { fail(ps, "out of memory"); return; }
        if (!accept(ps, ",")) break;
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected variable name");
            return;
        }
    }
    if (dcount == 1) {
        *out = decls[0];
        free(decls);
    } else {
        out->kind = AST_ST_BLOCK;
        out->line = decls[0].line;
        out->col = decls[0].col;
        out->then_block.items = decls;
        out->then_block.count = dcount;
    }
    if (!ps->in_for_header && !accept(ps, ";")) {
        fail(ps, "expected ';' after declaration");
    }
}

/* 局部类型声明：class/interface/enum/record/@interface */
static void parse_local_type_decl(Parser *ps, AstStmt *out, int kind) {
    const Token *kw = cur_tok(ps);
    ps->pos++;
    if (kind == DECL_ANNOTATION) {
        if (!cur_is(ps, "interface")) {
            fail(ps, "expected 'interface' after '@'");
            return;
        }
        ps->pos++;
    }
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
        fail(ps, "expected type name");
        return;
    }
    const Token *id = &ps->t[ps->pos];
    char *name = dup_text(id->text);
    ps->pos++;
    if (!name) { fail(ps, "out of memory"); return; }
    AstClass *outer = ps->current_class;
    AstClass *child = add_nested_class(ps, name, id->line, id->col);
    if (!child) { free(name); fail(ps, "out of memory"); return; }
    child->is_local = 1;
    if (!parse_type_header(ps, child, kind, name, id->line, id->col)) {
        free(name);
        return;
    }
    free(name);
    ps->pos++; /* '{' */
    ps->current_class = child;
    if (kind == DECL_ENUM) parse_enum_body(ps, child);
    else parse_class_body(ps, child);
    if (!ps->failed) expect(ps, "}");
    ps->current_class = outer;
    out->kind = AST_ST_LOCAL_CLASS;
    out->line = kw->line;
    out->col = kw->col;
    out->local_class_name = dup_text(child->name);
    out->local_class_kind = kind;
    if (!out->local_class_name) fail(ps, "out of memory");
}

/* 单语句体：if/while/for/do 的控制体既可以是块，也可以是单条语句或空语句。
   块形式保持原有作用域；单语句包装成只含一项的块，空语句包装为空块。 */
static AstBlock parse_body_block(Parser *ps) {
    AstBlock b;
    b.items = NULL;
    b.count = 0;
    if (cur_is(ps, "{")) return parse_block(ps);
    if (accept(ps, ";")) return b;
    b.items = calloc(1, sizeof(AstStmt));
    if (!b.items) {
        fail(ps, "out of memory");
        return b;
    }
    parse_stmt(ps, &b.items[0]);
    if (ps->failed) return b;
    b.count = 1;
    return b;
}

static void parse_stmt(Parser *ps, AstStmt *out) {
    memset(out, 0, sizeof(*out));
    const Token *t = cur_tok(ps);
    out->line = t->line;
    out->col = t->col;

    if (t->kind == TK_EOF) {
        fail(ps, "unexpected end of file");
        return;
    }
    if (cur_is(ps, "}")) {
        fail(ps, "unexpected '}'");
        return;
    }
    if (cur_is(ps, "{")) {
        out->kind = AST_ST_BLOCK;
        out->then_block = parse_block(ps);
        return;
    }

    /* 标签语句：IDENT ':' statement */
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, ":")) {
        const char *lname = ps->t[ps->pos].text;
        ps->pos += 2;
        AstStmt *child = calloc(1, sizeof(AstStmt));
        if (!child) {
            fail(ps, "out of memory");
            return;
        }
        if (accept(ps, ";")) {
            child->kind = AST_ST_BLOCK;
            child->line = t->line;
            child->col = t->col;
        } else {
            parse_stmt(ps, child);
            if (ps->failed) {
                free(child->name);
                free(child);
                return;
            }
        }
        out->kind = AST_ST_LABEL;
        out->label = dup_text(lname);
        out->labeled_stmt = child;
        if (!out->label) fail(ps, "out of memory");
        return;
    }

    /* 带注解的局部变量/局部类型声明 */
    if (cur_is(ps, "@") || cur_is(ps, "final")) {
        int save = ps->pos;
        int ann_start = ps->pos;
        if (cur_is(ps, "@") && !(tok_is(ps, ps->pos + 1, "interface"))) {
            skip_annotations_text(ps);
        }
        int ann_final = 0;
        while (cur_is(ps, "final") || cur_is(ps, "abstract") ||
               cur_is(ps, "strictfp")) {
            if (cur_is(ps, "final")) ann_final = 1;
            ps->pos++;
        }
        int ann_end = ps->pos;
        int had_cleanup = tokens_have_cleanup(ps, ann_start, ann_end);
        if (cur_is(ps, "@") && tok_is(ps, ps->pos + 1, "interface")) {
            parse_local_type_decl(ps, out, DECL_ANNOTATION);
            return;
        }
        if (cur_is(ps, "class")) { parse_local_type_decl(ps, out, DECL_CLASS); return; }
        if (cur_is(ps, "interface")) { parse_local_type_decl(ps, out, DECL_INTERFACE); return; }
        if (cur_is(ps, "enum")) { parse_local_type_decl(ps, out, DECL_ENUM); return; }
        if (cur_is(ps, "record") && ps->pos + 1 < ps->n &&
        ps->t[ps->pos + 1].kind == TK_IDENT)
        { parse_local_type_decl(ps, out, DECL_RECORD); return; }
        if (local_type_ahead(ps, ps->pos)) {
            parse_local_decl_stmt(ps, out, ann_final);
            if (had_cleanup) out->is_cleanup = 1;
            return;
        }
        if (ps->pos != save) {
            ps->pos = save;
            if (cur_is(ps, "final")) {
                /* 普通表达式从不以 final 开头；保持旧错误定位 */
            }
        }
    }
    if (cur_is(ps, "@") && tok_is(ps, ps->pos + 1, "interface")) {
        parse_local_type_decl(ps, out, DECL_ANNOTATION);
        return;
    }
    if (cur_is(ps, "class")) { parse_local_type_decl(ps, out, DECL_CLASS); return; }
    if (cur_is(ps, "interface")) { parse_local_type_decl(ps, out, DECL_INTERFACE); return; }
    if (cur_is(ps, "enum")) { parse_local_type_decl(ps, out, DECL_ENUM); return; }
    if (cur_is(ps, "record") && ps->pos + 1 < ps->n &&
        ps->t[ps->pos + 1].kind == TK_IDENT)
        { parse_local_type_decl(ps, out, DECL_RECORD); return; }

    /* yield expr;（switch 表达式 arm 中的产出语句） */
    if (cur_is(ps, "yield") && !tok_is(ps, ps->pos + 1, "=") &&
        !tok_is(ps, ps->pos + 1, ".") && !tok_is(ps, ps->pos + 1, "(") &&
        !tok_is(ps, ps->pos + 1, "[") && !tok_is(ps, ps->pos + 1, ";") &&
        !tok_is(ps, ps->pos + 1, "++") && !tok_is(ps, ps->pos + 1, "--")) {
        ps->pos++;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header && !accept(ps, ";")) {
            fail(ps, "expected ';' after yield");
            return;
        }
        out->kind = AST_ST_YIELD;
        out->expr = e;
        return;
    }

    if (at_println(ps)) {
        int is_err = tok_is(ps, ps->pos + 2, "err");
        int no_nl = tok_is(ps, ps->pos + 4, "print");
        ps->pos += 6;
        AstExpr *e = NULL;
        if (!tok_is(ps, ps->pos, ")")) e = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        accept(ps, ";");
        out->kind = AST_ST_PRINT;
        out->print_err = is_err;
        out->print_no_newline = no_nl;
        out->expr = e;
        return;
    }

    /* 显式构造器调用 super(...) / this(...)。JLS 8.8.7.1 要求它必须是
       构造器的第一条语句，位置合法性由 sema 检查（这里只做语法）。 */
    if ((cur_is(ps, "super") || cur_is(ps, "this")) && tok_is(ps, ps->pos + 1, "(")) {
        int is_super = cur_is(ps, "super");
        ps->pos++;
        out->kind = AST_ST_CTOR_CALL;
        out->is_super = is_super;
        if (parse_arg_list(ps, &out->args, &out->arg_count) != 0) return;
        accept(ps, ";");
        return;
    }

    if (cur_is(ps, "return")) {
        ps->pos++;
        out->kind = AST_ST_RETURN;
        if (accept(ps, ";")) {
            out->expr = NULL;
            return;
        }
        if (!ps->in_for_header) { /* 常规方法体 */ }
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header) accept(ps, ";");
        out->expr = e;
        return;
    }

    if (cur_is(ps, "break")) {
        ps->pos++;
        out->kind = AST_ST_BREAK;
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
            out->label = dup_text(ps->t[ps->pos].text);
            if (!out->label) { fail(ps, "out of memory"); return; }
            ps->pos++;
        }
        if (!accept(ps, ";")) { fail(ps, "expected ';' after break"); return; }
        return;
    }

    if (cur_is(ps, "continue")) {
        ps->pos++;
        out->kind = AST_ST_CONTINUE;
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
            out->label = dup_text(ps->t[ps->pos].text);
            if (!out->label) { fail(ps, "out of memory"); return; }
            ps->pos++;
        }
        if (!accept(ps, ";")) { fail(ps, "expected ';' after continue"); return; }
        return;
    }

    if (cur_is(ps, "switch")) {
        parse_switch(ps, out);
        return;
    }

    if (cur_is(ps, "if")) {
        ps->pos++;
        expect(ps, "(");
        AstExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = AST_ST_IF;
        out->expr = cond;
        out->then_block = parse_body_block(ps);
        if (ps->failed) return;
        if (accept(ps, "else")) {
            out->else_block = parse_body_block(ps);
            if (ps->failed) return;
        }
        return;
    }

    if (cur_is(ps, "throw")) {
        ps->pos++;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        accept(ps, ";");
        out->kind = AST_ST_THROW;
        out->expr = e;
        return;
    }

    if (cur_is(ps, "try")) {
        ps->pos++;
        out->kind = AST_ST_TRY;
        if (cur_is(ps, "(")) {
            ps->pos++;
            int rcap = 4;
            while (!cur_is(ps, ")") && !ps->failed) {
                AstResource r;
                memset(&r, 0, sizeof(r));
                const Token *rt = cur_tok(ps);
                r.line = rt->line;
                r.col = rt->col;
                skip_annotations(ps);
                /* Java 9 资源变量形式 try (r)：单个标识符后接 ')' 或 ';' */
                if (cur_tok(ps)->kind == TK_IDENT && ps->pos + 1 < ps->n &&
                    (tok_is(ps, ps->pos + 1, ")") || tok_is(ps, ps->pos + 1, ";"))) {
                    r.is_var_ref = 1;
                    r.var_name = dup_text(cur_tok(ps)->text);
                    ps->pos++;
                } else {
                    while (cur_is(ps, "final")) {
                        ps->pos++;
                        skip_annotations(ps);
                    }
                    AstTypeRef rty;
                    if (!parse_type(ps, &rty)) {
                        fail(ps, "expected resource type");
                        break;
                    }
                    r.type = rty;
                    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                        fail(ps, "expected resource variable name");
                        break;
                    }
                    r.var_name = dup_text(ps->t[ps->pos].text);
                    ps->pos++;
                    if (!accept(ps, "=")) {
                        fail(ps, "expected '=' in resource declaration");
                        break;
                    }
                    r.init = parse_expr(ps);
                    if (ps->failed) break;
                }
                if (!r.var_name) {
                    fail(ps, "out of memory");
                    break;
                }
                if (!out->resources || out->resource_count >= rcap) {
                    rcap *= 2;
                    AstResource *tmp = realloc(out->resources,
                                               (size_t)rcap * sizeof(AstResource));
                    if (!tmp) {
                        fail(ps, "out of memory");
                        break;
                    }
                    out->resources = tmp;
                }
                out->resources[out->resource_count++] = r;
                if (accept(ps, ";")) continue;
                break;
            }
            if (ps->failed) return;
            if (!accept(ps, ")")) {
                fail(ps, "expected ')' after try-with-resources");
                return;
            }
        }
        out->try_block = parse_block(ps);
        if (ps->failed) return;
        int cap = 4;
        int n = 0;
        AstCatch *catches = calloc((size_t)cap, sizeof(AstCatch));
        if (!catches) {
            fail(ps, "out of memory");
            return;
        }
        while (accept(ps, "catch")) {
            expect(ps, "(");
            skip_annotations(ps);
            while (cur_is(ps, "final")) {
                ps->pos++;
                skip_annotations(ps);
            }
            char **ctypes = NULL;
            int ctype_count = 0;
            for (;;) {
                char *ctq = parse_type_name_raw(ps);
                if (!ctq) {
                    fail(ps, "expected exception type in catch");
                    for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                    free(ctypes);
                    free(catches);
                    return;
                }
                char **ctmp = realloc(ctypes,
                                      (size_t)(ctype_count + 1) * sizeof(char *));
                if (!ctmp) {
                    free(ctq);
                    fail(ps, "out of memory");
                    for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                    free(ctypes);
                    free(catches);
                    return;
                }
                ctypes = ctmp;
                ctypes[ctype_count] = ctq;
                ctype_count++;
                if (accept(ps, "|")) continue;
                break;
            }
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected catch variable name");
                for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                free(ctypes);
                free(catches);
                return;
            }
            const char *vname = ps->t[ps->pos].text;
            int cline = ps->t[ps->pos].line;
            int ccol = ps->t[ps->pos].col;
            ps->pos++;
            expect(ps, ")");
            if (n >= cap) {
                cap *= 2;
                AstCatch *tmp = realloc(catches, (size_t)cap * sizeof(AstCatch));
                if (!tmp) {
                    fail(ps, "out of memory");
                    for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                    free(ctypes);
                    free(catches);
                    return;
                }
                catches = tmp;
            }
            memset(&catches[n], 0, sizeof(AstCatch));
            catches[n].type_names = ctypes;
            catches[n].type_count = ctype_count;
            catches[n].var_name = dup_text(vname);
            catches[n].line = cline;
            catches[n].col = ccol;
            catches[n].body = parse_block(ps);
            if (ps->failed || !catches[n].var_name) {
                for (int k = 0; k < ctype_count; k++) free(ctypes[k]);
                free(ctypes);
                free(catches);
                return;
            }
            n++;
        }
        out->has_finally = 0;
        if (accept(ps, "finally")) {
            out->finally_block = parse_block(ps);
            if (ps->failed) {
                free(catches);
                return;
            }
            out->has_finally = 1;
        }
        if (n == 0 && !out->has_finally && out->resource_count == 0) {
            fail(ps, "try requires catch or finally");
            free(catches);
            return;
        }
        if (n == 0) {
            free(catches);
            out->catches = NULL;
            out->catch_count = 0;
        } else {
            out->catches = catches;
            out->catch_count = n;
        }
        return;
    }

    if (cur_is(ps, "while")) {
        ps->pos++;
        expect(ps, "(");
        AstExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = AST_ST_WHILE;
        out->expr = cond;
        out->then_block = parse_body_block(ps);
        return;
    }

    if (cur_is(ps, "do")) {
        ps->pos++;
        out->kind = AST_ST_DO;
        out->then_block = parse_body_block(ps);
        if (ps->failed) return;
        if (!accept(ps, "while")) {
            fail(ps, "expected 'while' after do body");
            return;
        }
        expect(ps, "(");
        out->expr = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        if (!accept(ps, ";")) {
            fail(ps, "expected ';' after do-while");
            return;
        }
        return;
    }

    if (cur_is(ps, "for")) {
        parse_for(ps, out);
        return;
    }

    /* synchronized (expr) { ... } */
    if (cur_is(ps, "synchronized")) {
        ps->pos++;
        expect(ps, "(");
        AstExpr *lock = parse_expr(ps);
        if (ps->failed) return;
        expect(ps, ")");
        out->kind = AST_ST_SYNC;
        out->expr = lock;
        out->then_block = parse_block(ps);
        return;
    }

    /* assert expr; → if (!expr) throw new AssertionError();（始终检查，无 -ea） */
    if (cur_is(ps, "assert")) {
        const Token *at = cur_tok(ps);
        ps->pos++;
        AstExpr *cond = parse_expr(ps);
        if (ps->failed) return;
        if (accept(ps, ":")) {
            /* assert cond : detail; 的 detail 只检查语法 */
            AstExpr *detail = parse_expr(ps);
            if (ps->failed) return;
            (void)detail;
        }
        accept(ps, ";");
        AstExpr *notc = new_node(AST_EX_NOT);
        if (!notc) { fail(ps, "out of memory"); return; }
        notc->line = at->line;
        notc->col = at->col;
        notc->u.operand = cond;

        AstExpr *ne = new_node(AST_EX_NEW_OBJECT);
        if (!ne) { fail(ps, "out of memory"); return; }
        ne->line = at->line;
        ne->col = at->col;
        ne->u.new_object.cls = dup_text("AssertionError");
        ne->u.new_object.desc = NULL;
        ne->u.new_object.args = NULL;
        ne->u.new_object.arg_count = 0;
        if (!ne->u.new_object.cls) { fail(ps, "out of memory"); return; }

        AstStmt *th = calloc(1, sizeof(AstStmt));
        if (!th) { fail(ps, "out of memory"); return; }
        th->kind = AST_ST_THROW;
        th->line = at->line;
        th->col = at->col;
        th->expr = ne;

        out->kind = AST_ST_IF;
        out->expr = notc;
        out->then_block.items = th;
        out->then_block.count = 1;
        return;
    }

    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        (tok_is(ps, ps->pos + 1, "(") ||
         (tok_is(ps, ps->pos + 1, ".") &&
          ps->pos + 2 < ps->n && ps->t[ps->pos + 2].kind == TK_IDENT &&
          tok_is(ps, ps->pos + 3, "(")))) {
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header) accept(ps, ";");
        out->kind = AST_ST_EXPR;
        out->expr = e;
        return;
    }

    if (incdec_stmt_ahead(ps)) {
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header) accept(ps, ";");
        out->kind = AST_ST_EXPR;
        out->expr = e;
        return;
    }

    /* 局部声明：可选注解/final，基本类型 / var / 泛型 / 数组 / 引用类型 */
    {
        int local_is_final = 0;
        int ann_start = ps->pos;
        if (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface")) {
            skip_annotations(ps);
        }
        while (cur_is(ps, "final")) {
            local_is_final = 1;
            ps->pos++;
            if (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface"))
                skip_annotations(ps);
        }
        int had_cleanup = tokens_have_cleanup(ps, ann_start, ps->pos);
        if (local_type_ahead(ps, ps->pos)) {
            parse_local_decl_stmt(ps, out, local_is_final);
            if (had_cleanup) out->is_cleanup = 1;
            return;
        }
    }

    /* a.f = v / a.b.f = v / obj.field op= v。
       支持嵌套字段接收者；最后一个点后的标识符是被写字段。 */
    AstBinOp field_cop = AST_OP_ADD;
    int field_compound = 0;
    int field_rhs_pos = -1;
    int field_final_token = -1;
    int field_start_token = ps->pos;
    if (ps->pos + 2 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, ".")) {
        int scan = ps->pos + 1;
        while (scan + 1 < ps->n && tok_is(ps, scan, ".") &&
               ps->t[scan + 1].kind == TK_IDENT) {
            field_final_token = scan + 1;
            scan += 2;
        }
        if (field_final_token >= 0 && scan < ps->n) {
            if (tok_is(ps, scan, "=")) {
                field_rhs_pos = scan + 1;
            } else {
                int eq_pos = -1;
                field_compound =
                    compound_op_at(ps, scan, &field_cop, &eq_pos);
                if (field_compound) field_rhs_pos = eq_pos + 1;
            }
        }
    }
    if (field_rhs_pos >= 0) {
        const char *obj_name = ps->t[ps->pos].text;
        const char *fname = ps->t[field_final_token].text;
        int line = ps->t[ps->pos].line;
        int col = ps->t[ps->pos].col;
        ps->pos = field_rhs_pos;
        AstExpr *value = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header) accept(ps, ";");

        /* super.x = v 的接收者是「以父类类型看待的 this」，不是变量名 */
        AstExpr *obj = strcmp(obj_name, "super") == 0 ? new_node(AST_EX_SUPER)
                                                     : new_node(AST_EX_NAME);
        if (!obj) { fail(ps, "out of memory"); return; }
        obj->line = line;
        obj->col = col;
        if (obj->kind == AST_EX_NAME) {
            obj->u.name.name = dup_text(obj_name);
            obj->u.name.is_field = 0;
            if (!obj->u.name.name) { fail(ps, "out of memory"); return; }
        }

        /* 构造 a.b.c 中除最后字段 c 外的接收者链 a.b。 */
        for (int field_token = field_start_token + 2;
             field_token < field_final_token;
             field_token += 2) {
            AstExpr *link = new_node(AST_EX_FIELD);
            if (!link) { fail(ps, "out of memory"); return; }
            link->line = ps->t[field_token].line;
            link->col = ps->t[field_token].col;
            link->u.field.object = obj;
            link->u.field.name = dup_text(ps->t[field_token].text);
            if (!link->u.field.name) { fail(ps, "out of memory"); return; }
            obj = link;
        }

        out->kind = AST_ST_FIELD_STORE;
        out->object = obj;
        out->name = dup_text(fname);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = value;
        out->is_compound = field_compound;
        out->compound_op = field_cop;
        return;
    }

    /* a[i] = v 或 a[i][j] = v：语法上保留名字，类型与 slot 交给 Lower */
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        tok_is(ps, ps->pos + 1, "[")) {
        const char *name = ps->t[ps->pos].text;
        ps->pos += 2;              /* 标识符 + '[' */
        AstExpr *index = parse_expr(ps);
        if (ps->failed) return;
        if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
        AstExpr *index2 = NULL;
        AstExpr *index3 = NULL;
        if (accept(ps, "[")) {
            index2 = parse_expr(ps);
            if (ps->failed) return;
            if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
            if (accept(ps, "[")) {
                index3 = parse_expr(ps);
                if (ps->failed) return;
                if (!accept(ps, "]")) { fail(ps, "expected ']'"); return; }
            }
        }
        AstBinOp arr_cop = AST_OP_ADD;
        int arr_eq = -1;
        int arr_compound = compound_op_at(ps, ps->pos, &arr_cop, &arr_eq);
        if (accept(ps, "=")) {
            arr_compound = 0;
        } else if (arr_compound) {
            ps->pos = arr_eq + 1;
        } else {
            fail(ps, "expected '=' in array assignment");
            return;
        }
        AstExpr *value = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header) accept(ps, ";");

        out->kind = AST_ST_ARRAY_STORE;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->index = index;
        out->index2 = index2;
        out->index3 = index3;
        out->expr = value;
        out->is_compound = arr_compound;
        out->compound_op = arr_cop;
        return;
    }

    AstBinOp local_cop = AST_OP_ADD;
    int local_eq = -1;
    int local_compound =
        ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        compound_op_at(ps, ps->pos + 1, &local_cop, &local_eq);
    if (ps->pos + 1 < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        (tok_is(ps, ps->pos + 1, "=") || local_compound)) {
        const char *name = ps->t[ps->pos].text;
        ps->pos = local_compound ? local_eq + 1 : ps->pos + 2;
        AstExpr *e = parse_expr(ps);
        if (ps->failed) return;
        if (!ps->in_for_header) accept(ps, ";");
        out->kind = AST_ST_ASSIGN;
        out->name = dup_text(name);
        if (!out->name) { fail(ps, "out of memory"); return; }
        out->expr = e;
        out->is_compound = local_compound;
        out->compound_op = local_cop;
        return;
    }

    /* 通用表达式语句兜底：链式调用、new、cast、字面量等 */
    {
        int kind = cur_tok(ps)->kind;
        const char *txt = cur_tok(ps)->text ? cur_tok(ps)->text : "";
        int starts_expr = kind == TK_IDENT || kind == TK_NUMBER ||
                          kind == TK_LITERAL ||
                          !strcmp(txt, "(") || !strcmp(txt, "!") ||
                          !strcmp(txt, "~") || !strcmp(txt, "+") ||
                          !strcmp(txt, "-") || !strcmp(txt, "++") ||
                          !strcmp(txt, "--");
        if (starts_expr) {
            int save = ps->pos;
            AstExpr *e = parse_expr(ps);
            if (ps->failed) return;
            if (e && (cur_is(ps, ";") || cur_is(ps, "}") ||
                      (ps->in_for_header && cur_is(ps, ",")))) {
                if (!ps->in_for_header) accept(ps, ";");
                out->kind = AST_ST_EXPR;
                out->expr = e;
                return;
            }
            ps->pos = save;
        }
    }

    {
        char msg[96];
        const Token *cur = cur_tok(ps);
        if (cur->kind == TK_IDENT || cur->kind == TK_NUMBER)
            snprintf(msg, sizeof(msg), "unsupported statement near '%s'", cur->text);
        else
            snprintf(msg, sizeof(msg), "unsupported statement near '%s'",
                     cur->text[0] ? cur->text : lex_kind_name(cur->kind));
        fail(ps, msg);
    }
}

/* for-each 合成名计数，保证同方法内不撞名 */
static int g_foreach_id;

/* 把 for (Type x : arr) body 脱糖成索引 for */
static int parse_foreach(Parser *ps, AstStmt *out, AstTypeRef elem_ty,
                         const char *var_name, const Token *var_tok) {
    AstExpr *arr = parse_expr(ps);
    if (ps->failed || !arr) return -1;
    expect(ps, ")");
    AstBlock user = parse_body_block(ps);
    if (ps->failed) return -1;

    /* 统一保留为 AST_ST_FOREACH：语义阶段根据迭代表达式类型区分数组与 Iterable。 */
    out->kind = AST_ST_FOREACH;
    out->type = elem_ty;
    out->name = dup_text(var_name);
    out->expr = arr;
    out->then_block = user;
    out->line = var_tok->line;
    out->col = var_tok->col;
    if (!out->name) fail(ps, "out of memory");
    return 0;

    char iname[32], aname[32];
    int id = g_foreach_id++;
    snprintf(iname, sizeof(iname), "$fe_i%d", id);
    snprintf(aname, sizeof(aname), "$fe_a%d", id);

    /* { ArrTy $a = arr; for (int $i=0; $i < $a.length; $i=$i+1) { T x=$a[$i]; body } } */
    AstStmt *items = calloc(2, sizeof(AstStmt));
    if (!items) { fail(ps, "out of memory"); return -1; }

    /* 数组临时：类型在 sema 用右值类型；这里先记 OBJECT 占位，DECL 用 VOID 会失败——
       用与元素相关的数组类型不可靠，改用「不写死」：声明为与 arr 同型靠 sema。
       教学简化：要求循环变量类型已知，数组临时用循环变量类型的一维数组描述困难，
       故直接用 for 三次访问 arr（副作用数组表达式教学上少见）。 */
    free(items);

    AstStmt *init = calloc(1, sizeof(AstStmt));
    AstStmt *update = calloc(1, sizeof(AstStmt));
    if (!init || !update) {
        free(init); free(update);
        fail(ps, "out of memory");
        return -1;
    }
    init->kind = AST_ST_DECL;
    init->line = var_tok->line;
    init->col = var_tok->col;
    init->type = ast_ty_builtin(AST_TY_INT);
    init->name = dup_text(iname);
    {
        AstExpr *z = new_node(AST_EX_INT);
        if (!z || !init->name) { fail(ps, "out of memory"); return -1; }
        z->line = var_tok->line; z->col = var_tok->col;
        z->u.int_value = 0;
        init->expr = z;
    }

    AstExpr *idx_name = new_node(AST_EX_NAME);
    AstExpr *arr_len_base = new_node(AST_EX_NAME);
    /* 条件用副本：length 与下标各需一份 arr 树——简单名则复制名字；否则只允许简单名 arr */
    if (arr->kind != AST_EX_NAME) {
        /* 复杂迭代表达式（数组返回/方法调用/List 等）：P1 保留 AST_ST_FOREACH，
           语义阶段再决定数组脱糖或 Iterable 迭代协议。 */
        out->kind = AST_ST_FOREACH;
        out->type = elem_ty;
        out->name = dup_text(var_name);
        out->expr = arr;
        out->then_block = user;
        out->line = var_tok->line;
        out->col = var_tok->col;
        if (!out->name) fail(ps, "out of memory");
        return 0;
    }
    if (!idx_name || !arr_len_base) { fail(ps, "out of memory"); return -1; }
    idx_name->line = var_tok->line; idx_name->col = var_tok->col;
    idx_name->u.name.name = dup_text(iname);
    idx_name->u.name.is_field = 0;
    arr_len_base->line = arr->line; arr_len_base->col = arr->col;
    arr_len_base->u.name.name = dup_text(arr->u.name.name);
    arr_len_base->u.name.is_field = 0;

    AstExpr *len = new_node(AST_EX_ARRAY_LENGTH);
    if (!len || !idx_name->u.name.name || !arr_len_base->u.name.name) {
        fail(ps, "out of memory");
        return -1;
    }
    len->line = arr->line; len->col = arr->col;
    len->u.operand = arr_len_base;

    AstExpr *cond = new_node(AST_EX_CMP);
    if (!cond) { fail(ps, "out of memory"); return -1; }
    cond->line = var_tok->line; cond->col = var_tok->col;
    cond->u.cmp.op = AST_CMP_LT;
    cond->u.cmp.lhs = idx_name;
    cond->u.cmp.rhs = len;
    cond->u.cmp.is_ref = 0;

    /* update: $i = $i + 1 */
    {
        AstExpr *lhs = new_node(AST_EX_NAME);
        AstExpr *one = new_node(AST_EX_INT);
        AstExpr *add = new_node(AST_EX_BIN);
        if (!lhs || !one || !add) { fail(ps, "out of memory"); return -1; }
        lhs->line = var_tok->line; lhs->col = var_tok->col;
        lhs->u.name.name = dup_text(iname);
        lhs->u.name.is_field = 0;
        one->u.int_value = 1;
        one->line = var_tok->line; one->col = var_tok->col;
        add->line = var_tok->line; add->col = var_tok->col;
        add->u.bin.op = AST_OP_ADD;
        add->u.bin.lhs = lhs;
        add->u.bin.rhs = one;
        update->kind = AST_ST_ASSIGN;
        update->line = var_tok->line;
        update->col = var_tok->col;
        update->name = dup_text(iname);
        update->expr = add;
        if (!update->name || !lhs->u.name.name) { fail(ps, "out of memory"); return -1; }
    }

    AstStmt *decl = calloc(1, sizeof(AstStmt));
    if (!decl) { fail(ps, "out of memory"); return -1; }
    decl->kind = AST_ST_DECL;
    decl->line = var_tok->line;
    decl->col = var_tok->col;
    decl->type = elem_ty;
    decl->name = dup_text(var_name);
    {
        AstExpr *abase = new_node(AST_EX_NAME);
        AstExpr *iuse = new_node(AST_EX_NAME);
        AstExpr *load = new_node(AST_EX_ARRAY_LOAD);
        if (!abase || !iuse || !load || !decl->name) {
            fail(ps, "out of memory");
            return -1;
        }
        abase->u.name.name = dup_text(arr->u.name.name);
        abase->u.name.is_field = 0;
        abase->line = arr->line; abase->col = arr->col;
        iuse->u.name.name = dup_text(iname);
        iuse->u.name.is_field = 0;
        iuse->line = var_tok->line; iuse->col = var_tok->col;
        load->line = var_tok->line; load->col = var_tok->col;
        load->u.at.array = abase;
        load->u.at.index = iuse;
        decl->expr = load;
        if (!abase->u.name.name || !iuse->u.name.name) {
            fail(ps, "out of memory");
            return -1;
        }
    }

    AstStmt *body_items = calloc((size_t)(user.count + 1), sizeof(AstStmt));
    if (!body_items) { fail(ps, "out of memory"); return -1; }
    body_items[0] = *decl;
    free(decl);
    for (int i = 0; i < user.count; i++) body_items[i + 1] = user.items[i];
    free(user.items);

    out->kind = AST_ST_FOR;
    out->for_init = init;
    out->for_cond = cond;
    out->for_update = update;
    out->for_body.items = body_items;
    out->for_body.count = user.count + 1;
    /* arr 由 ast_alloc_expr 登记，勿手动 free；未挂入树的节点由 ast_free 统一回收 */
    (void)arr;
    return 0;
}

static void parse_for(Parser *ps, AstStmt *out) {
    ps->pos++;                 /* for */
    expect(ps, "(");
    if (ps->failed) return;

    /* for (Type x : arr) — 增强 for，仅数组 */
    {
        int save = ps->pos;
        skip_annotations(ps);
        while (cur_is(ps, "final")) {
            ps->pos++;
            skip_annotations(ps);
        }
        AstTypeRef ety;
        if (parse_type(ps, &ety) && ps->pos < ps->n &&
            ps->t[ps->pos].kind == TK_IDENT) {
            const Token *vtok = &ps->t[ps->pos];
            const char *vname = vtok->text;
            ps->pos++;
            int post_dims = 0;
            while (cur_is(ps, "[")) {
                int s2 = ps->pos;
                ps->pos++;
                if (!accept(ps, "]")) { ps->pos = s2; break; }
                post_dims++;
            }
            if (post_dims > 0) ety = type_with_dims(ety, post_dims);
            if (accept(ps, ":")) {
                if (parse_foreach(ps, out, ety, vname, vtok) != 0) return;
                return;
            }
        }
        ps->pos = save;
    }

    AstStmt *init = NULL;
    ps->in_for_header = 1;
    if (!cur_is(ps, ";")) {
        init = calloc(1, sizeof(AstStmt));
        if (!init) { fail(ps, "out of memory"); return; }
        parse_stmt(ps, init);
        if (ps->failed) {
            free(init->name);
            free(init);
            ps->in_for_header = 0;
            return;
        }
        while (accept(ps, ",")) {
            AstStmt extra;
            parse_stmt(ps, &extra);
            if (ps->failed) { ps->in_for_header = 0; return; }
        }
        ps->in_for_header = 0;
        if (!accept(ps, ";")) {
            fail(ps, "expected ';' in for header");
            return;
        }
    } else {
        ps->in_for_header = 0;
        ps->pos++;
    }

    AstExpr *cond = NULL;
    if (!cur_is(ps, ";")) {
        cond = parse_expr(ps);
        if (ps->failed) {
            if (init) {
                free(init->name);
                free(init);
            }
            return;
        }
    }
    expect(ps, ";");

    AstStmt *update = NULL;
    if (!cur_is(ps, ")")) {
        update = calloc(1, sizeof(AstStmt));
        if (!update) {
            fail(ps, "out of memory");
            if (init) {
                free(init->name);
                free(init);
            }
            return;
        }
        /* 更新表达式：赋值/调用/自增，支持逗号分隔 */
        ps->in_for_header = 1;
        parse_stmt(ps, update);
        while (!ps->failed && accept(ps, ",")) {
            AstStmt extra;
            parse_stmt(ps, &extra);
        }
        ps->in_for_header = 0;
        if (ps->failed) {
            free(update->name);
            free(update);
            if (init) {
                free(init->name);
                free(init);
            }
            return;
        }
    }
    expect(ps, ")");

    AstBlock body = parse_body_block(ps);
    if (ps->failed) {
        if (init) {
            free(init->name);
            free(init);
        }
        if (update) {
            free(update->name);
            free(update);
        }
        free(body.items);
        return;
    }

    out->kind = AST_ST_FOR;
    out->for_init = init;
    out->for_cond = cond;
    out->for_update = update;
    out->for_body = body;
}

/* switch 块内语句：直到下一个 case/default/} */
static AstBlock parse_switch_body(Parser *ps) {
    AstBlock b;
    b.items = NULL;
    b.count = 0;
    int cap = 0;

    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        if (cur_is(ps, "case") || cur_is(ps, "default")) break;
        if (accept(ps, ";")) continue;
        int before = ps->pos;
        AstStmt s;
        parse_stmt(ps, &s);
        if (ps->failed) break;
        if (ps->pos == before) {
            fail(ps, "unexpected token");
            break;
        }
        if (b.count >= cap) {
            cap = cap ? cap * 2 : 4;
            AstStmt *tmp = realloc(b.items, (size_t)cap * sizeof(AstStmt));
            if (!tmp) {
                fail(ps, "out of memory");
                break;
            }
            b.items = tmp;
        }
        b.items[b.count++] = s;
    }
    return b;
}

/* ---------- P2.6 模式 switch / 记录模式解析与语句降级 ---------- */
static int pat_reserved_word(const char *s) {
    if (!s) return 1;
    static const char *const reserved[] = {
        "null", "true", "false", "new", "this", "super", "default",
        "case", "switch", "if", "else", "while", "for", "do", "return",
        "throw", "try", "catch", "finally", "break", "continue", "yield",
        "instanceof", "class", "interface", "enum", "record", "public",
        "private", "protected", "static", "final", "abstract", "void",
        NULL
    };
    for (int i = 0; reserved[i]; i++)
        if (!strcmp(s, reserved[i])) return 1;
    return 0;
}

static char *pat_parse_dotted(Parser *ps) {
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) return NULL;
    size_t cap = 64, len = 0;
    char *out = calloc(cap, 1);
    if (!out) return NULL;
    for (;;) {
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) break;
        const char *seg = ps->t[ps->pos].text;
        size_t n = strlen(seg);
        if (len + n + 2 > cap) {
            cap = (len + n + 2) * 2;
            char *nb = realloc(out, cap);
            if (!nb) { free(out); return NULL; }
            out = nb;
        }
        if (len > 0) out[len++] = '.';
        memcpy(out + len, seg, n);
        len += n;
        out[len] = 0;
        ps->pos++;
        if (cur_is(ps, ".") && ps->pos + 1 < ps->n &&
            ps->t[ps->pos + 1].kind == TK_IDENT) {
            ps->pos++;
            continue;
        }
        break;
    }
    if (len == 0) { free(out); return NULL; }
    return out;
}

static void pat_comp_add(AstSwitchCase *c, char *ty, char *nm) {
    char **nt = realloc(c->pat_comp_types,
                        (size_t)(c->pat_comp_count + 1) * sizeof(char *));
    if (!nt) { free(ty); free(nm); return; }
    c->pat_comp_types = nt;
    char **nn = realloc(c->pat_comp_names,
                        (size_t)(c->pat_comp_count + 1) * sizeof(char *));
    if (!nn) { free(ty); free(nm); return; }
    c->pat_comp_names = nn;
    c->pat_comp_types[c->pat_comp_count] = ty;
    c->pat_comp_names[c->pat_comp_count] = nm;
    c->pat_comp_count++;
}

/* 尝试把当前位置解析成一个 switch 模式标签；失败时回退并返回 0。 */
static int try_parse_case_pattern(Parser *ps, AstSwitchCase *c) {
    int save = ps->pos;
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) return 0;
    const char *first = ps->t[ps->pos].text;
    if (pat_reserved_word(first)) return 0;
    char *ty = pat_parse_dotted(ps);
    if (!ty) { ps->pos = save; return 0; }
    if (cur_is(ps, "(")) {
        ps->pos++;
        if (accept(ps, ")")) {
            c->is_pattern = 1;
            c->is_record_pattern = 1;
            c->pat_type = ty;
            return 1;
        }
        for (;;) {
            char *ct = pat_parse_dotted(ps);
            if (!ct) { free(ty); ps->pos = save; return 0; }
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT ||
                pat_reserved_word(ps->t[ps->pos].text)) {
                free(ct);
                free(ty);
                ps->pos = save;
                return 0;
            }
            char *cn = dup_text(ps->t[ps->pos].text);
            ps->pos++;
            pat_comp_add(c, ct, cn);
            if (accept(ps, ",")) continue;
            if (accept(ps, ")")) break;
            free(ty);
            ps->pos = save;
            return 0;
        }
        c->is_pattern = 1;
        c->is_record_pattern = 1;
        c->pat_type = ty;
        return 1;
    }
    if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
        !pat_reserved_word(ps->t[ps->pos].text)) {
        int np = ps->pos;
        ps->pos++;
        if (cur_is(ps, ":") || cur_is(ps, "->") || cur_is(ps, ",") ||
            (cur_is(ps, "-") && tok_is(ps, ps->pos + 1, ">"))) {
            c->is_pattern = 1;
            c->pat_type = ty;
            c->pat_name = dup_text(ps->t[np].text);
            return 1;
        }
    }
    free(ty);
    ps->pos = save;
    return 0;
}

static AstTypeRef pat_type_from_name(const char *name) {
    if (!name) return ast_ty_object("java/lang/Object");
    if (!strcmp(name, "int")) return ast_ty_builtin(AST_TY_INT);
    if (!strcmp(name, "long")) return ast_ty_builtin(AST_TY_LONG);
    if (!strcmp(name, "boolean")) return ast_ty_builtin(AST_TY_BOOL);
    if (!strcmp(name, "byte")) return ast_ty_builtin(AST_TY_BYTE);
    if (!strcmp(name, "short")) return ast_ty_builtin(AST_TY_SHORT);
    if (!strcmp(name, "char")) return ast_ty_builtin(AST_TY_CHAR);
    if (!strcmp(name, "float")) return ast_ty_builtin(AST_TY_FLOAT);
    if (!strcmp(name, "double")) return ast_ty_builtin(AST_TY_DOUBLE);
    if (!strcmp(name, "var")) return ast_ty_object("java/lang/Object");
    if (!strcmp(name, "String")) return ast_ty_builtin(AST_TY_STRING);
    return ast_ty_object(name);
}

static AstExpr *pat_mk_name(const char *name, int line, int col) {
    AstExpr *e = new_node(AST_EX_NAME);
    if (!e) return NULL;
    e->line = line; e->col = col;
    e->u.name.name = dup_text(name);
    if (!e->u.name.name) { free(e); return NULL; }
    return e;
}

static AstExpr *pat_mk_cast(AstExpr *op, const char *type_name,
                            int line, int col) {
    AstExpr *e = new_node(AST_EX_CAST);
    if (!e) return NULL;
    e->line = line; e->col = col;
    e->u.typeop.operand = op;
    e->u.typeop.type_name = dup_text(type_name ? type_name : "Object");
    if (!e->u.typeop.type_name) { free(e); return NULL; }
    return e;
}

static AstExpr *pat_mk_instanceof(AstExpr *op, const char *type_name,
                                  int line, int col) {
    AstExpr *e = new_node(AST_EX_INSTANCEOF);
    if (!e) return NULL;
    e->line = line; e->col = col;
    e->u.typeop.operand = op;
    e->u.typeop.type_name = dup_text(type_name);
    if (!e->u.typeop.type_name) { free(e); return NULL; }
    return e;
}

static AstStmt *pat_mk_decl(AstTypeRef ty, const char *name, AstExpr *init,
                            int line, int col) {
    AstStmt *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = AST_ST_DECL;
    s->line = line; s->col = col;
    s->type = ty;
    s->name = dup_text(name);
    s->expr = init;
    if (!s->name) { free(s); return NULL; }
    return s;
}

static AstStmt *pat_mk_block(int line, int col) {
    AstStmt *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = AST_ST_BLOCK;
    s->line = line; s->col = col;
    return s;
}

static int pat_block_add(AstBlock *b, AstStmt *s) {
    if (!s) return -1;
    AstStmt *items = realloc(b->items, (size_t)(b->count + 1) * sizeof(*items));
    if (!items) { free(s); return -1; }
    b->items = items;
    b->items[b->count++] = *s;
    free(s);
    return 0;
}

static int pat_append_body(AstBlock *dst, const AstBlock *src) {
    for (int i = 0; i < src->count; i++) {
        const AstStmt *s = &src->items[i];
        if (s->kind == AST_ST_BREAK && !s->label) continue;
        AstStmt *cp = calloc(1, sizeof(*cp));
        if (!cp) return -1;
        *cp = *s;
        if (pat_block_add(dst, cp) != 0) return -1;
    }
    return 0;
}

static AstExpr *pat_equality_cond(const char *sel_name, const AstExpr *lab,
                                  int line, int col) {
    AstExpr *sel = pat_mk_name(sel_name, line, col);
    if (!sel) return NULL;
    if (lab->kind == AST_EX_NULL) {
        AstExpr *e = new_node(AST_EX_CMP);
        if (!e) { free(sel); return NULL; }
        e->line = line; e->col = col;
        e->u.cmp.op = AST_CMP_EQ;
        e->u.cmp.lhs = sel;
        e->u.cmp.rhs = new_node(AST_EX_NULL);
        return e;
    }
    /* 常量标签：共享只读标签节点，与降级后的比较条件共用。 */
    AstExpr *e = new_node(AST_EX_CMP);
    if (!e) { free(sel); return NULL; }
    e->line = line; e->col = col;
    e->u.cmp.op = AST_CMP_EQ;
    e->u.cmp.lhs = sel;
    e->u.cmp.rhs = (AstExpr *)lab;
    return e;
}

static int parse_desugar_pattern_switch(Parser *ps, AstStmt *out,
                                         const AstBlock *bodies) {
    int line = out->line, col = out->col;
    int pattern_idx = -1;
    for (int i = 0; i < out->case_count; i++) {
        if (out->cases[i].is_pattern) { pattern_idx = i; break; }
    }
    if (pattern_idx < 0) return 0;
    static int pat_switch_counter = 0;
    char sel_name[48];
    snprintf(sel_name, sizeof(sel_name), "$patSel%d", pat_switch_counter++);
    AstExpr *sel_init = out->expr;
    AstStmt *decl = pat_mk_decl(ast_ty_object("Object"), sel_name, sel_init,
                                line, col);
    if (!decl) { fail(ps, "out of memory"); return -1; }

    AstStmt *chain = NULL;
    for (int i = out->case_count - 1; i >= 0; i--) {
        AstSwitchCase *c = &out->cases[i];
        if (c->is_default) {
            AstStmt *blk = pat_mk_block(c->line, c->col);
            if (!blk) { fail(ps, "out of memory"); return -1; }
            if (pat_append_body(&blk->then_block, &bodies[i]) != 0) {
                fail(ps, "out of memory"); return -1;
            }
            chain = blk;
            continue;
        }
        AstExpr *cond = NULL;
        if (c->is_pattern) {
            AstExpr *sel = pat_mk_name(sel_name, c->line, c->col);
            if (!sel) { fail(ps, "out of memory"); return -1; }
            cond = pat_mk_instanceof(sel, c->pat_type, c->line, c->col);
        } else if (c->label_count > 0) {
            for (int k = 0; k < c->label_count; k++) {
                AstExpr *ec = pat_equality_cond(sel_name, c->labels[k],
                                                c->line, c->col);
                if (!ec) { fail(ps, "out of memory"); return -1; }
                if (!cond) cond = ec;
                else {
                    AstExpr *or = new_node(AST_EX_LOGIC);
                    if (!or) { fail(ps, "out of memory"); return -1; }
                    or->line = c->line; or->col = c->col;
                    or->u.logic.op = AST_LOGI_OR;
                    or->u.logic.lhs = cond;
                    or->u.logic.rhs = ec;
                    cond = or;
                }
            }
        } else {
            continue;
        }
        if (!cond) { fail(ps, "out of memory"); return -1; }
        AstStmt *blk = pat_mk_block(c->line, c->col);
        if (!blk) { fail(ps, "out of memory"); return -1; }
        if (c->is_pattern) {
            if (c->is_record_pattern) {
                AstExpr *sel = pat_mk_name(sel_name, c->line, c->col);
                AstExpr *cast = pat_mk_cast(sel, c->pat_type, c->line, c->col);
                AstStmt *rd = pat_mk_decl(pat_type_from_name(c->pat_type),
                                          "$recPat", cast, c->line, c->col);
                if (!rd || pat_block_add(&blk->then_block, rd) != 0) {
                    fail(ps, "out of memory"); return -1;
                }
                for (int k = 0; k < c->pat_comp_count; k++) {
                    AstExpr *recv = pat_mk_name("$recPat", c->line, c->col);
                    AstExpr *call = new_node(AST_EX_CALL);
                    AstExpr *cst = NULL;
                    if (!recv || !call) { fail(ps, "out of memory"); return -1; }
                    call->line = c->line; call->col = c->col;
                    call->u.call.receiver = recv;
                    call->u.call.name = dup_text(c->pat_comp_names[k]);
                    cst = pat_mk_cast(call, c->pat_comp_types[k],
                                      c->line, c->col);
                    AstStmt *cd = pat_mk_decl(
                        pat_type_from_name(c->pat_comp_types[k]),
                        c->pat_comp_names[k], cst, c->line, c->col);
                    if (!call->u.call.name || !cst || !cd ||
                        pat_block_add(&blk->then_block, cd) != 0) {
                        fail(ps, "out of memory"); return -1;
                    }
                }
            } else if (c->pat_name) {
                AstExpr *sel = pat_mk_name(sel_name, c->line, c->col);
                AstExpr *cast = pat_mk_cast(sel, c->pat_type, c->line, c->col);
                AstStmt *vd = pat_mk_decl(pat_type_from_name(c->pat_type),
                                          c->pat_name, cast, c->line, c->col);
                if (!vd || pat_block_add(&blk->then_block, vd) != 0) {
                    fail(ps, "out of memory"); return -1;
                }
            }
        }
        if (pat_append_body(&blk->then_block, &bodies[i]) != 0) {
            fail(ps, "out of memory"); return -1;
        }
        AstStmt *iff = calloc(1, sizeof(*iff));
        if (!iff) { fail(ps, "out of memory"); return -1; }
        iff->kind = AST_ST_IF;
        iff->line = c->line; iff->col = c->col;
        iff->expr = cond;
        iff->then_block = blk->then_block;
        free(blk);
        if (chain) {
            AstStmt *wrap = pat_mk_block(c->line, c->col);
            if (!wrap) { fail(ps, "out of memory"); return -1; }
            if (pat_block_add(&wrap->then_block, chain) != 0) {
                fail(ps, "out of memory"); return -1;
            }
            iff->else_block = wrap->then_block;
            free(wrap);
        }
        chain = iff;
    }
    AstStmt *root = pat_mk_block(line, col);
    if (!root) { fail(ps, "out of memory"); return -1; }
    if (pat_block_add(&root->then_block, decl) != 0) {
        fail(ps, "out of memory"); return -1;
    }
    if (chain && pat_block_add(&root->then_block, chain) != 0) {
        fail(ps, "out of memory"); return -1;
    }
    *out = *root;
    free(root);
    return 1;
}

static void parse_switch_common(Parser *ps, AstStmt *out, int as_expr) {
    ps->pos++; /* switch */
    expect(ps, "(");
    AstExpr *sel = parse_expr(ps);
    if (ps->failed) return;
    expect(ps, ")");
    expect(ps, "{");
    out->kind = AST_ST_SWITCH;
    out->expr = sel;
    out->cases = NULL;
    out->case_count = 0;
    int cap = 0;
    int seen_default = 0;

    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        const Token *t = cur_tok(ps);
        if (!cur_is(ps, "case") && !cur_is(ps, "default")) {
            fail(ps, "expected case or default in switch");
            return;
        }
        if (out->case_count >= cap) {
            cap = cap ? cap * 2 : 8;
            AstSwitchCase *tmp = realloc(out->cases, (size_t)cap * sizeof(AstSwitchCase));
            if (!tmp) {
                fail(ps, "out of memory");
                return;
            }
            out->cases = tmp;
        }
        AstSwitchCase *c = &out->cases[out->case_count];
        memset(c, 0, sizeof(*c));
        c->line = t->line;
        c->col = t->col;

        if (cur_is(ps, "default")) {
            if (seen_default) {
                fail(ps, "duplicate default label in switch");
                return;
            }
            seen_default = 1;
            ps->pos++;
            c->is_default = 1;
        } else {
            ps->pos++; /* case */
            int lcap = 0;
            if (try_parse_case_pattern(ps, c)) {
                lcap = 0;
            } else {
            for (;;) {
                ps->stop_at_arrow = 1;
                AstExpr *lab = parse_expr(ps);
                ps->stop_at_arrow = 0;
                if (ps->failed) return;
                if (c->label_count >= lcap) {
                    lcap = lcap ? lcap * 2 : 2;
                    AstExpr **tmp = realloc(c->labels, (size_t)lcap * sizeof(AstExpr *));
                    if (!tmp) { fail(ps, "out of memory"); return; }
                    c->labels = tmp;
                }
                c->labels[c->label_count++] = lab;
                if (!accept(ps, ",")) break;
            }
            c->label = c->labels[0];
            }
        }

        int is_arrow = 0;
        if (cur_is(ps, "-") && tok_is(ps, ps->pos + 1, ">")) {
            ps->pos += 2;
            is_arrow = 1;
        } else if (cur_is(ps, ":")) {
            ps->pos++;
        } else {
            fail(ps, "expected ':' or '->' after switch label");
            return;
        }
        c->arrow = is_arrow;
        if (is_arrow) {
            if (cur_is(ps, "{")) {
                c->body = parse_block(ps);
            } else if (cur_is(ps, "throw")) {
                AstStmt *one = calloc(1, sizeof(AstStmt));
                if (!one) { fail(ps, "out of memory"); return; }
                parse_stmt(ps, one);
                if (ps->failed) { free(one); return; }
                c->body.items = one;
                c->body.count = 1;
            } else {
                AstExpr *val = parse_expr(ps);
                if (ps->failed) return;
                accept(ps, ";");
                AstStmt *one = calloc(1, sizeof(AstStmt));
                if (!one) { fail(ps, "out of memory"); return; }
                one->kind = AST_ST_EXPR;
                one->line = t->line;
                one->col = t->col;
                one->expr = val;
                c->body.items = one;
                c->body.count = 1;
            }
        } else {
            c->body = parse_switch_body(ps);
        }
        if (ps->failed) return;
        out->case_count++;
    }
    expect(ps, "}");
    int has_pat = 0;
    for (int i = 0; i < out->case_count; i++)
        if (out->cases[i].is_pattern) has_pat = 1;
    if (has_pat && !ps->failed) {
        if (as_expr) {
            fail(ps, "pattern switch expression not supported");
            return;
        }
        AstBlock *bodies = calloc((size_t)out->case_count, sizeof(AstBlock));
        if (!bodies) { fail(ps, "out of memory"); return; }
        for (int i = 0; i < out->case_count; i++)
            bodies[i] = out->cases[i].body;
        if (parse_desugar_pattern_switch(ps, out, bodies) < 0)
            fail(ps, "out of memory");
        free(bodies);
        if (ps->failed) return;
    }
    (void)as_expr;
}

static void parse_switch(Parser *ps, AstStmt *out) {
    parse_switch_common(ps, out, 0);
}

static AstExpr *parse_switch_expr(Parser *ps) {
    const Token *t = cur_tok(ps);
    AstStmt *sw = calloc(1, sizeof(AstStmt));
    if (!sw) { fail(ps, "out of memory"); return NULL; }
    sw->line = t->line;
    sw->col = t->col;
    parse_switch_common(ps, sw, 1);
    if (ps->failed) { free(sw); return NULL; }
    AstExpr *e = new_node(AST_EX_SWITCH);
    if (!e) { free(sw); fail(ps, "out of memory"); return NULL; }
    mark_pos(e, t);
    e->u.switch_expr.stmt = sw;
    return e;
}

static AstBlock parse_block(Parser *ps) {
    AstBlock b;
    b.items = NULL;
    b.count = 0;
    int cap = 0;

    if (!accept(ps, "{")) {
        fail(ps, "expected '{'");
        return b;
    }

    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        if (accept(ps, ";")) continue;
        int before = ps->pos;
        AstStmt s;
        parse_stmt(ps, &s);
        if (ps->failed) break;
        if (ps->pos == before) {
            fail(ps, "unexpected token");
            break;
        }
        if (b.count >= cap) {
            cap = cap ? cap * 2 : 8;
            AstStmt *tmp = realloc(b.items, (size_t)cap * sizeof(AstStmt));
            if (!tmp) {
                fail(ps, "out of memory");
                break;
            }
            b.items = tmp;
        }
        b.items[b.count++] = s;
    }
    expect(ps, "}");
    return b;
}

/* 跳过修饰符；把 static/abstract/default/final 与访问修饰符都记下来。
   abstract 与 default 只对方法有意义（JLS 8.4.3 / 9.4）。 */
static int parse_modifiers(Parser *ps, int *saw_static, int *access,
                           int *saw_abstract, int *saw_default,
                           int *saw_final, int *saw_synchronized,
                           int *saw_native) {
    int any = 0;
    if (saw_static) *saw_static = 0;
    if (access) *access = AST_ACCESS_PACKAGE;
    if (saw_abstract) *saw_abstract = 0;
    if (saw_default) *saw_default = 0;
    if (saw_final) *saw_final = 0;
    if (saw_synchronized) *saw_synchronized = 0;
    if (saw_native) *saw_native = 0;
    for (;;) {
        if (cur_is(ps, "@") && !tok_is(ps, ps->pos + 1, "interface")) {
            skip_annotations(ps);
            any = 1;
            continue;
        }
        if (cur_is(ps, "non") && tok_is(ps, ps->pos + 1, "-") &&
            tok_is(ps, ps->pos + 2, "sealed")) {
            ps->pos += 3;
            any = 1;
            continue;
        }
        if (cur_is(ps, "sealed") || cur_is(ps, "strictfp") ||
            cur_is(ps, "transient") || cur_is(ps, "volatile")) {
            ps->pos++;
            any = 1;
            continue;
        }
        if (!(cur_is(ps, "public") || cur_is(ps, "private") ||
              cur_is(ps, "protected") || cur_is(ps, "static") ||
              cur_is(ps, "final") || cur_is(ps, "abstract") ||
              cur_is(ps, "default") || cur_is(ps, "synchronized") ||
              cur_is(ps, "native"))) break;
        if (cur_is(ps, "static")) {
            if (saw_static) *saw_static = 1;
        } else if (cur_is(ps, "abstract")) {
            if (saw_abstract) *saw_abstract = 1;
        } else if (cur_is(ps, "default")) {
            if (saw_default) *saw_default = 1;
        } else if (cur_is(ps, "final")) {
            if (saw_final) *saw_final = 1;
        } else if (cur_is(ps, "synchronized")) {
            if (saw_synchronized) *saw_synchronized = 1;
        } else if (cur_is(ps, "native")) {
            if (saw_native) *saw_native = 1;
        } else if (access) {
            if (cur_is(ps, "public")) *access = AST_ACCESS_PUBLIC;
            else if (cur_is(ps, "private")) *access = AST_ACCESS_PRIVATE;
            else if (cur_is(ps, "protected")) *access = AST_ACCESS_PROTECTED;
        }
        ps->pos++;
        any = 1;
    }
    return any;
}

static AstTypeRef type_with_dims(AstTypeRef base, int dims) {
    if (dims <= 0) return base;
    if (dims > 3) dims = 3; /* P1 只解析语法；更高维在语义阶段限制 */
    switch (base.kind) {
        case AST_TY_INT:
            return ast_ty_builtin(dims == 1 ? AST_TY_INT_ARRAY :
                                  dims == 2 ? AST_TY_INT_ARRAY2 : AST_TY_INT_ARRAY3);
        case AST_TY_LONG:
            return ast_ty_builtin(dims == 1 ? AST_TY_LONG_ARRAY :
                                  dims == 2 ? AST_TY_LONG_ARRAY2 : AST_TY_LONG_ARRAY3);
        case AST_TY_FLOAT:
            return ast_ty_builtin(dims == 1 ? AST_TY_FLOAT_ARRAY :
                                  dims == 2 ? AST_TY_FLOAT_ARRAY2 : AST_TY_FLOAT_ARRAY3);
        case AST_TY_DOUBLE:
            return ast_ty_builtin(dims == 1 ? AST_TY_DOUBLE_ARRAY :
                                  dims == 2 ? AST_TY_DOUBLE_ARRAY2 : AST_TY_DOUBLE_ARRAY3);
        case AST_TY_BYTE:
            return ast_ty_builtin(dims == 1 ? AST_TY_BYTE_ARRAY :
                                  dims == 2 ? AST_TY_BYTE_ARRAY2 : AST_TY_BYTE_ARRAY3);
        case AST_TY_CHAR:
            return ast_ty_builtin(dims == 1 ? AST_TY_CHAR_ARRAY :
                                  dims == 2 ? AST_TY_CHAR_ARRAY2 : AST_TY_CHAR_ARRAY3);
        case AST_TY_SHORT:
            return ast_ty_builtin(dims == 1 ? AST_TY_SHORT_ARRAY :
                                  dims == 2 ? AST_TY_SHORT_ARRAY2 : AST_TY_SHORT_ARRAY3);
        case AST_TY_BOOL:
            return ast_ty_builtin(dims == 1 ? AST_TY_BOOL_ARRAY :
                                  dims == 2 ? AST_TY_BOOL_ARRAY2 : AST_TY_BOOL_ARRAY3);
        case AST_TY_STRING:
            return ast_ty_builtin(dims == 1 ? AST_TY_STRING_ARRAY :
                                  dims == 2 ? AST_TY_STRING_ARRAY2 : AST_TY_STRING_ARRAY3);
        case AST_TY_OBJECT: {
            const char *comp = base.cls ? base.cls : "java/lang/Object";
            if (!strcmp(comp, "java/lang/String")) comp = "java/lang/String";
            AstTypeRef arr = ast_ty_ref_array(comp, dims - 1);
            /* 组件类型的泛型实参/签名随数组一起保留（如 Class<?>[]）。 */
            arr.type_args = base.type_args;
            arr.sig = base.sig;
            return arr;
        }
        default:
            return base;
    }
}

static int parse_type(Parser *ps, AstTypeRef *out) {
    ps->tsink_count = 0;
    int prefix_len = ps->tpath_len;
    unsigned char save_prefix[24];
    if (prefix_len > 0) memcpy(save_prefix, ps->tpath, (size_t)prefix_len);
    int base_start = ps->tsink_count;
    collect_type_annos(ps);
    AstTypeRef base = ast_ty_builtin(AST_TY_VOID);
    int is_prim = 0;
    if (accept(ps, "int")) { base = ast_ty_builtin(AST_TY_INT); is_prim = 1; }
    else if (accept(ps, "long")) { base = ast_ty_builtin(AST_TY_LONG); is_prim = 1; }
    else if (accept(ps, "float")) { base = ast_ty_builtin(AST_TY_FLOAT); is_prim = 1; }
    else if (accept(ps, "double")) { base = ast_ty_builtin(AST_TY_DOUBLE); is_prim = 1; }
    else if (accept(ps, "byte")) { base = ast_ty_builtin(AST_TY_BYTE); is_prim = 1; }
    else if (accept(ps, "char")) { base = ast_ty_builtin(AST_TY_CHAR); is_prim = 1; }
    else if (accept(ps, "short")) { base = ast_ty_builtin(AST_TY_SHORT); is_prim = 1; }
    else if (accept(ps, "boolean")) { base = ast_ty_builtin(AST_TY_BOOL); is_prim = 1; }
    else if (accept(ps, "void")) { base = ast_ty_builtin(AST_TY_VOID); is_prim = 1; }
    else if (accept(ps, "String")) { base = ast_ty_builtin(AST_TY_STRING); }
    else if (accept(ps, "Object")) { base = ast_ty_object("java/lang/Object"); }
    else if (accept(ps, "var")) { base = ast_ty_object("var"); }
    else if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT) {
        char *targs = NULL;
        char *q = parse_type_name_parts(ps, &targs);
        if (!q) { free(targs); return 0; }
        int found = 0;
        const AstClass *cl = ast_find_class(ps->p, q);
        if (cl && cl->name && strcmp(cl->name, q) == 0) { found = 1; }
        if (!found && !strcmp(q, "java/lang/Object")) base = ast_ty_object("java/lang/Object");
        else base = ast_ty_object(q);
        base.type_args = targs;
    } else {
        return 0;
    }
    (void)is_prim;
    int base_end = ps->tsink_count;
    /* 类型注解 + 数组维度：javac 语义下最左侧的 [] 是最外层数组；
       @A String[] 的 @A 在元素上 → [ARRAY]，String @A [] → []。 */
    int dims = 0;
    int suffix_idx[64], suffix_j[64], suffix_n = 0;
    for (;;) {
        int mark = ps->tsink_count;
        collect_type_annos(ps);
        if (!cur_is(ps, "[")) break;
        ps->pos++;
        int j = ++dims;
        collect_type_annos(ps);
        int mark_end = ps->tsink_count;
        for (int k = mark; k < mark_end && suffix_n < 64; k++) {
            suffix_idx[suffix_n] = k;
            suffix_j[suffix_n] = j;
            suffix_n++;
        }
        if (!accept(ps, "]")) {
            fail(ps, "expected ']' in array type");
            return 0;
        }
    }
    for (int k = 0; k < suffix_n; k++) {
        AstAnno *a = ps->tsink[suffix_idx[k]];
        a->type_path_len = prefix_len;
        if (prefix_len > 0) memcpy(a->type_path, save_prefix, (size_t)prefix_len);
        anno_path_append_arr(a, suffix_j[k] - 1);
    }
    for (int k = base_start; k < base_end; k++)
        anno_path_insert_arr(ps->tsink[k], prefix_len, dims);
    *out = type_with_dims(base, dims);
    return 1;
}

/* 吃掉 Type... 的三个 '.'（lexer 拆成三个符号） */
static int accept_ellipsis(Parser *ps) {
    if (tok_is(ps, ps->pos, ".") && tok_is(ps, ps->pos + 1, ".") &&
        tok_is(ps, ps->pos + 2, ".")) {
        ps->pos += 3;
        return 1;
    }
    return 0;
}

/* 元素类型 → 一维数组类型（varargs 形参） */
static AstTypeRef type_as_array1(AstTypeRef elem) {
    switch (elem.kind) {
        case AST_TY_INT: return ast_ty_builtin(AST_TY_INT_ARRAY);
        case AST_TY_LONG: return ast_ty_builtin(AST_TY_LONG_ARRAY);
        case AST_TY_FLOAT: return ast_ty_builtin(AST_TY_FLOAT_ARRAY);
        case AST_TY_DOUBLE: return ast_ty_builtin(AST_TY_DOUBLE_ARRAY);
        case AST_TY_BYTE: return ast_ty_builtin(AST_TY_BYTE_ARRAY);
        case AST_TY_CHAR: return ast_ty_builtin(AST_TY_CHAR_ARRAY);
        case AST_TY_SHORT: return ast_ty_builtin(AST_TY_SHORT_ARRAY);
        case AST_TY_STRING: return ast_ty_builtin(AST_TY_STRING_ARRAY);
        case AST_TY_OBJECT: {
            if (elem.cls && strcmp(elem.cls, "java/lang/String") == 0)
                return ast_ty_builtin(AST_TY_STRING_ARRAY);
            AstTypeRef arr =
                ast_ty_ref_array(elem.cls ? elem.cls : "java/lang/Object", 0);
            arr.type_args = elem.type_args;
            return arr;
        }
        default:
            return ast_ty_builtin(AST_TY_VOID);
    }
}

static void parse_params(Parser *ps, AstMethod *m) {
    if (!accept(ps, "(")) { fail(ps, "expected '('"); return; }
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, ")")) {
        if (m->is_varargs) {
            fail(ps, "varargs parameter must be the last parameter");
            return;
        }
        int pstart = ps->pos;
        int pcount = 0;
        AstAnno **plist = NULL;
        char *pann = NULL;
        plist = parse_annos_both(ps, &pann, &pcount);
        while (cur_is(ps, "final")) ps->pos++;
        (void)pstart;
        AstTypeRef type;
        if (!parse_type(ps, &type)) {
            free(pann);
            fail(ps, "expected parameter type");
            return;
        }
        if (type.kind == AST_TY_VOID) { free(pann); fail(ps, "void parameter"); return; }
        int is_va = 0;
        if (accept_ellipsis(ps)) {
            AstTypeRef arr = type_as_array1(type);
            if (arr.kind == AST_TY_VOID) {
                free(pann);
                fail(ps, "unsupported varargs element type");
                return;
            }
            type = arr;
            is_va = 1;
        }
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            free(pann);
            fail(ps, "expected parameter name");
            return;
        }
        const char *pname = ps->t[ps->pos].text;
        ps->pos++;
        /* C 风格数组参数：int a[] / String b[][] */
        int post_dims = 0;
        while (cur_is(ps, "[")) {
            int save = ps->pos;
            ps->pos++;
            skip_annotations(ps);
            if (!accept(ps, "]")) { ps->pos = save; break; }
            post_dims++;
            skip_annotations(ps);
        }
        if (post_dims > 0) type = type_with_dims(type, post_dims);
        AstParam *params = realloc(m->params, (size_t)(m->param_count + 1) * sizeof(*params));
        if (!params) { free(pann); fail(ps, "out of memory"); return; }
        m->params = params;
        /* TYPE_USE：parse_type 收集的深层注解 + 形参前导注解补数组路径 */
        {
            int extra_dims = (is_va ? 1 : 0) + post_dims;
            prepend_array_dims_to_sink(ps, extra_dims);
            fixup_leading_type_paths(plist, pcount, ty_array_dims(type));
            plist = merge_type_annos(ps, plist, &pcount);
        }
        AstParam *np = &m->params[m->param_count];
        memset(np, 0, sizeof(*np));
        np->name = dup_text(pname);
        np->type = type;
        np->annotations = pann;
        np->anno_list = plist;
        np->anno_count = pcount;
        if (!np->name) { free(pann); fail(ps, "out of memory"); return; }
        m->param_count++;
        if (is_va) m->is_varargs = 1;
        if (!accept(ps, ",")) break;
    }
    expect(ps, ")");
}

/* 方法/构造器的 throws 子句：throws Type1, Type2 */
static void parse_throws(Parser *ps, AstMethod *m) {
    if (!accept(ps, "throws")) return;
    for (;;) {
        skip_annotations(ps);
        char *qn = parse_type_name_raw(ps);
        if (!qn) {
            fail(ps, "expected exception type in throws clause");
            return;
        }
        char **tmp = realloc(m->throws_names,
                             (size_t)(m->throws_count + 1) * sizeof(char *));
        if (!tmp) {
            free(qn);
            fail(ps, "out of memory");
            return;
        }
        m->throws_names = tmp;
        m->throws_names[m->throws_count] = qn;
        m->throws_count++;
        if (!accept(ps, ",")) break;
    }
}

/* enum E { A, B(1) { ... }; ... }
   真实枚举模型：E extends java.lang.Enum，常量字段带 ACC_ENUM，构造器为
   private (String name, int ordinal, ...用户参数) 并调用 super(name, ordinal)，
   合成 values() 与 valueOf(String)。常量类体生成匿名子类 E$anonN extends E。 */
static AstExpr *enum_name_expr(const char *name, int line, int col) {
    AstExpr *e = new_node(AST_EX_NAME);
    if (!e) return NULL;
    e->line = line;
    e->col = col;
    e->u.name.name = dup_text(name);
    return e;
}

static AstStmt enum_super_name_ordinal(int line, int col) {
    AstStmt st;
    memset(&st, 0, sizeof(st));
    st.kind = AST_ST_CTOR_CALL;
    st.is_super = 1;
    st.line = line;
    st.col = col;
    st.args = calloc(2, sizeof(AstExpr *));
    if (st.args) {
        st.args[0] = enum_name_expr("$enumName", line, col);
        st.args[1] = enum_name_expr("$enumOrdinal", line, col);
        st.arg_count = 2;
    }
    return st;
}

static void parse_enum_body(Parser *ps, AstClass *cl) {
    char **names = NULL;
    AstExpr ***cargs = NULL;
    int *cargc = NULL;
    char **body_names = NULL;
    int nconst = 0;
    while (!ps->failed && ps->pos < ps->n) {
        skip_annotations(ps);
        if (ps->t[ps->pos].kind != TK_IDENT) break;
        int cline = ps->t[ps->pos].line;
        int ccol = ps->t[ps->pos].col;
        char **tmp = realloc(names, (size_t)(nconst + 1) * sizeof(char *));
        if (!tmp) { fail(ps, "out of memory"); return; }
        names = tmp;
        AstExpr ***ta = realloc(cargs, (size_t)(nconst + 1) * sizeof(*ta));
        if (!ta) { fail(ps, "out of memory"); return; }
        cargs = ta;
        int *tc = realloc(cargc, (size_t)(nconst + 1) * sizeof(int));
        if (!tc) { fail(ps, "out of memory"); return; }
        cargc = tc;
        char **tb = realloc(body_names, (size_t)(nconst + 1) * sizeof(char *));
        if (!tb) { fail(ps, "out of memory"); return; }
        body_names = tb;
        names[nconst] = dup_text(ps->t[ps->pos].text);
        cargs[nconst] = NULL;
        cargc[nconst] = 0;
        body_names[nconst] = NULL;
        if (!names[nconst]) { fail(ps, "out of memory"); return; }
        ps->pos++;
        if (cur_is(ps, "(")) {
            AstExpr **args = NULL;
            int arg_count = 0;
            if (parse_arg_list(ps, &args, &arg_count) != 0) return;
            cargs[nconst] = args;
            cargc[nconst] = arg_count;
        }
        if (cur_is(ps, "{")) {
            AstClass *ac = parse_anonymous_body(ps, cl->name);
            if (ps->failed || !ac) return;
            body_names[nconst] = dup_text(ac->name);
            if (!body_names[nconst]) { fail(ps, "out of memory"); return; }
        }
        (void)cline; (void)ccol;
        nconst++;
        if (accept(ps, ",")) {
            if (cur_is(ps, ";") || cur_is(ps, "}")) break;
            continue;
        }
        break;
    }
    accept(ps, ";");
    int members_pos = ps->pos;
    if (ps->failed) {
        for (int i = 0; i < nconst; i++) {
            free(names[i]); free(cargs[i]); free(body_names[i]);
        }
        free(names); free(cargs); free(cargc); free(body_names);
        return;
    }

    /* 枚举继承 java.lang.Enum（而非 Object） */
    free(cl->super_name);
    cl->super_name = dup_text("java/lang/Enum");
    if (!cl->super_name) { fail(ps, "out of memory"); return; }

    AstField *fields = calloc((size_t)(nconst ? nconst : 1), sizeof(AstField));
    AstMethod *methods = calloc(2, sizeof(AstMethod));
    if (!fields || !methods) {
        fail(ps, "out of memory");
        free(fields); free(methods);
        for (int i = 0; i < nconst; i++) {
            free(names[i]); free(cargs[i]); free(body_names[i]);
        }
        free(names); free(cargs); free(cargc); free(body_names);
        return;
    }
    cl->fields = fields;
    cl->field_count = nconst;

    for (int i = 0; i < nconst; i++) {
        AstField *f = &fields[i];
        f->name = names[i]; /* 所有权转移 */
        f->type = ast_ty_object(dup_text(cl->name));
        f->is_static = 1;
        f->is_final = 1;
        f->is_enum_constant = 1;
        f->access = AST_ACCESS_PUBLIC;
        f->line = cl->line;
        f->col = cl->col;
        AstExpr *ne = new_node(AST_EX_NEW_OBJECT);
        if (!ne) { fail(ps, "out of memory"); return; }
        ne->u.new_object.cls = dup_text(cl->name);
        if (body_names[i]) {
            ne->u.new_object.is_anonymous = 1;
            ne->u.new_object.anon_name = dup_text(body_names[i]);
        }
        int total = 2 + cargc[i];
        ne->u.new_object.args = calloc((size_t)total, sizeof(AstExpr *));
        if (!ne->u.new_object.cls || !ne->u.new_object.args) {
            fail(ps, "out of memory");
            return;
        }
        AstExpr *sn = new_node(AST_EX_STRING);
        AstExpr *ord = new_node(AST_EX_INT);
        if (!sn || !ord) { fail(ps, "out of memory"); return; }
        sn->u.string = dup_text(names[i]);
        ord->u.int_value = i;
        ne->u.new_object.args[0] = sn;
        ne->u.new_object.args[1] = ord;
        for (int k = 0; k < cargc[i]; k++)
            ne->u.new_object.args[2 + k] = cargs[i][k];
        ne->u.new_object.arg_count = total;
        f->init = ne;
    }

    /* public static E[] values() { E[] $va = new E[n]; $va[i] = E.Ci; return $va; } */
    AstMethod *mv = &methods[0];
    memset(mv, 0, sizeof(*mv));
    mv->name = dup_text("values");
    mv->return_type = ast_ty_ref_array(dup_text(cl->name), 0);
    mv->is_static = 1;
    mv->access = AST_ACCESS_PUBLIC;
    mv->line = cl->line;
    mv->col = cl->col;
    {
        int ns = 2 + nconst;
        AstStmt *st = calloc((size_t)ns, sizeof(AstStmt));
        if (!st) { fail(ps, "out of memory"); return; }
        st[0].kind = AST_ST_DECL;
        st[0].type = ast_ty_ref_array(dup_text(cl->name), 0);
        st[0].name = dup_text("$va");
        {
            AstExpr *na = new_node(AST_EX_NEW_ARRAY);
            AstExpr *sz = new_node(AST_EX_INT);
            if (!na || !sz || !st[0].name) { fail(ps, "out of memory"); return; }
            sz->u.int_value = nconst;
            na->u.new_array.elem_type = ast_ty_object(dup_text(cl->name));
            na->u.new_array.size = sz;
            na->u.new_array.dims = 1;
            st[0].expr = na;
        }
        for (int i = 0; i < nconst; i++) {
            AstExpr *ix = new_node(AST_EX_INT);
            AstExpr *cv = enum_name_expr(names[i], cl->line, cl->col);
            if (!ix || !cv) { fail(ps, "out of memory"); return; }
            ix->u.int_value = i;
            st[1 + i].kind = AST_ST_ARRAY_STORE;
            st[1 + i].name = dup_text("$va");
            st[1 + i].index = ix;
            st[1 + i].expr = cv;
            if (!st[1 + i].name) { fail(ps, "out of memory"); return; }
        }
        AstExpr *retn = enum_name_expr("$va", cl->line, cl->col);
        if (!retn) { fail(ps, "out of memory"); return; }
        st[1 + nconst].kind = AST_ST_RETURN;
        st[1 + nconst].expr = retn;
        mv->body.items = st;
        mv->body.count = ns;
    }

    /* public static E valueOf(String $vn) {
           if ($vn.equals("A")) return A; ...
           throw new IllegalArgumentException("No enum constant");
       } */
    AstMethod *mvo = &methods[1];
    memset(mvo, 0, sizeof(*mvo));
    mvo->name = dup_text("valueOf");
    mvo->return_type = ast_ty_object(dup_text(cl->name));
    mvo->is_static = 1;
    mvo->access = AST_ACCESS_PUBLIC;
    mvo->line = cl->line;
    mvo->col = cl->col;
    mvo->params = calloc(1, sizeof(AstParam));
    mvo->param_count = 1;
    if (!mvo->params) { fail(ps, "out of memory"); return; }
    mvo->params[0].name = dup_text("$vn");
    mvo->params[0].type = ast_ty_builtin(AST_TY_STRING);
    {
        int ns = nconst + 1;
        AstStmt *st = calloc((size_t)ns, sizeof(AstStmt));
        if (!st) { fail(ps, "out of memory"); return; }
        for (int i = 0; i < nconst; i++) {
            AstStmt *is = &st[i];
            is->kind = AST_ST_IF;
            is->line = cl->line;
            is->col = cl->col;
            AstExpr *recv = enum_name_expr("$vn", cl->line, cl->col);
            AstExpr *lit = new_node(AST_EX_STRING);
            AstExpr *call = new_node(AST_EX_CALL);
            if (!recv || !lit || !call) { fail(ps, "out of memory"); return; }
            lit->u.string = dup_text(names[i]);
            if (!lit->u.string) { fail(ps, "out of memory"); return; }
            call->line = cl->line;
            call->col = cl->col;
            call->u.call.name = dup_text("equals");
            call->u.call.receiver = recv;
            call->u.call.args = calloc(1, sizeof(AstExpr *));
            if (!call->u.call.name || !call->u.call.args) {
                fail(ps, "out of memory");
                return;
            }
            call->u.call.args[0] = lit;
            call->u.call.arg_count = 1;
            is->expr = call;
            is->then_block.items = calloc(1, sizeof(AstStmt));
            if (!is->then_block.items) { fail(ps, "out of memory"); return; }
            is->then_block.count = 1;
            is->then_block.items[0].kind = AST_ST_RETURN;
            is->then_block.items[0].expr =
                enum_name_expr(names[i], cl->line, cl->col);
        }
        AstStmt *th = &st[nconst];
        th->kind = AST_ST_THROW;
        th->line = cl->line;
        th->col = cl->col;
        AstExpr *ne = new_node(AST_EX_NEW_OBJECT);
        AstExpr *msg = new_node(AST_EX_STRING);
        if (!ne || !msg) { fail(ps, "out of memory"); return; }
        ne->u.new_object.cls = dup_text("java/lang/IllegalArgumentException");
        msg->u.string = dup_text("No enum constant");
        ne->u.new_object.args = calloc(1, sizeof(AstExpr *));
        if (!ne->u.new_object.cls || !msg->u.string || !ne->u.new_object.args) {
            fail(ps, "out of memory");
            return;
        }
        ne->u.new_object.args[0] = msg;
        ne->u.new_object.arg_count = 1;
        th->expr = ne;
        mvo->body.items = st;
        mvo->body.count = ns;
    }

    cl->methods = methods;
    cl->method_count = 2;
    free(names); free(cargs); free(cargc);
    for (int i = 0; i < nconst; i++) free(body_names[i]);
    free(body_names);

    /* 常量声明之后的成员：字段、构造器、方法、嵌套类型 */
    ps->pos = members_pos;
    if (!ps->failed && !cur_is(ps, "}")) parse_class_body(ps, cl);
    if (ps->failed) return;

    /* JLS 8.9：含 abstract 方法的枚举隐式 abstract（各常量类体负责实现）；
       常量类体作为匿名子类单独接受抽象方法检查。 */
    if (cl->is_enum) {
        for (int i = 0; i < cl->method_count; i++) {
            if (cl->methods[i].is_abstract) { cl->is_abstract = 1; break; }
        }
    }

    /* 构造器变换：追加隐式 (String $enumName, int $enumOrdinal) 前置参数，
       并在首句调用 super($enumName, $enumOrdinal)。无用户构造器时合成默认构造器。 */
    int has_ctor = 0;
    for (int i = 0; i < cl->method_count; i++)
        if (cl->methods[i].is_ctor) has_ctor = 1;
    if (!has_ctor) {
        AstMethod *nm = realloc(cl->methods,
                                (size_t)(cl->method_count + 1) * sizeof(*nm));
        if (!nm) { fail(ps, "out of memory"); return; }
        cl->methods = nm;
        AstMethod *m = &cl->methods[cl->method_count++];
        memset(m, 0, sizeof(*m));
        m->name = dup_text("<init>");
        m->is_ctor = 1;
        m->access = AST_ACCESS_PRIVATE;
        m->line = cl->line;
        m->col = cl->col;
        m->return_type = ast_ty_builtin(AST_TY_VOID);
        m->params = calloc(2, sizeof(AstParam));
        if (!m->params) { fail(ps, "out of memory"); return; }
        m->param_count = 2;
        m->params[0].name = dup_text("$enumName");
        m->params[0].type = ast_ty_builtin(AST_TY_STRING);
        m->params[1].name = dup_text("$enumOrdinal");
        m->params[1].type = ast_ty_builtin(AST_TY_INT);
        m->body.items = calloc(1, sizeof(AstStmt));
        if (!m->body.items) { fail(ps, "out of memory"); return; }
        m->body.count = 1;
        m->body.items[0] = enum_super_name_ordinal(cl->line, cl->col);
        if (!m->body.items[0].args) { fail(ps, "out of memory"); return; }
    } else {
        for (int i = 0; i < cl->method_count; i++) {
            AstMethod *m = &cl->methods[i];
            if (!m->is_ctor) continue;
            m->access = AST_ACCESS_PRIVATE;
            AstParam *np = realloc(m->params,
                                   (size_t)(m->param_count + 2) * sizeof(*np));
            if (!np) { fail(ps, "out of memory"); return; }
            m->params = np;
            if (m->param_count > 0)
                memmove(&m->params[2], &m->params[0],
                        (size_t)m->param_count * sizeof(*np));
            memset(&m->params[0], 0, sizeof(*np));
            memset(&m->params[1], 0, sizeof(*np));
            m->params[0].name = dup_text("$enumName");
            m->params[0].type = ast_ty_builtin(AST_TY_STRING);
            m->params[1].name = dup_text("$enumOrdinal");
            m->params[1].type = ast_ty_builtin(AST_TY_INT);
            m->param_count += 2;
            if (m->body.count > 0 && m->body.items[0].kind == AST_ST_CTOR_CALL) {
                /* this(...) 或 super(...)：前置 name/ordinal 实参 */
                AstStmt *cc = &m->body.items[0];
                int oldn = cc->arg_count;
                AstExpr **na = calloc((size_t)(oldn + 2), sizeof(AstExpr *));
                if (!na) { fail(ps, "out of memory"); return; }
                na[0] = enum_name_expr("$enumName", m->line, m->col);
                na[1] = enum_name_expr("$enumOrdinal", m->line, m->col);
                for (int k = 0; k < oldn; k++) na[2 + k] = cc->args[k];
                free(cc->args);
                cc->args = na;
                cc->arg_count = oldn + 2;
            } else {
                AstStmt sup = enum_super_name_ordinal(m->line, m->col);
                if (!sup.args) { fail(ps, "out of memory"); return; }
                AstStmt *items = realloc(m->body.items,
                                         (size_t)(m->body.count + 1) * sizeof(*items));
                if (!items) { fail(ps, "out of memory"); return; }
                m->body.items = items;
                memmove(&items[1], &items[0],
                        (size_t)m->body.count * sizeof(*items));
                items[0] = sup;
                m->body.count++;
            }
        }
    }
}
static AstClass *add_nested_class(Parser *ps, const char *name, int line, int col) {
    AstClass *outer = ps->current_class;
    if (!outer) {
        AstClass *solo = calloc(1, sizeof(*solo));
        if (!solo) return NULL;
        solo->name = dup_text(name ? name : "$anon");
        solo->src_name = ps->src_name;
        solo->line = line;
        solo->col = col;
        return solo;
    }
    AstClass *arr = realloc(outer->nested,
                            (size_t)(outer->nested_count + 1) * sizeof(*arr));
    if (!arr) return NULL;
    outer->nested = arr;
    AstClass *cl = &outer->nested[outer->nested_count++];
    memset(cl, 0, sizeof(*cl));
    cl->name = dup_text(name ? name : "$anon");
    cl->src_name = outer->src_name;
    cl->line = line;
    cl->col = col;
    if (!cl->name) return NULL;
    return cl;
}

/* 解析类型声明的头部：已读完类型名，当前位置在类型名之后。
   kind = DECL_CLASS / INTERFACE / ENUM / RECORD / ANNOTATION；
   成功时停在类体 '{'，返回 1。 */
static int parse_type_header(Parser *ps, AstClass *cl, int kind,
                             const char *name, int line, int col) {
    cl->name = dup_text(name);
    if (!cl->name) { fail(ps, "out of memory"); return 0; }
    cl->src_name = ps->src_name;
    cl->line = line;
    cl->col = col;
    cl->is_interface = kind == DECL_INTERFACE || kind == DECL_ANNOTATION;
    cl->is_enum = kind == DECL_ENUM;
    cl->is_record = kind == DECL_RECORD;
    if (cl->is_record) cl->is_final = 1;
    cl->is_annotation = kind == DECL_ANNOTATION;
    if (kind == DECL_INTERFACE || kind == DECL_ANNOTATION) cl->is_abstract = 1;
    if (kind == DECL_ANNOTATION &&
        add_iface_name(cl, "java/lang/annotation/Annotation") != 0) {
        fail(ps, "out of memory");
        return 0;
    }
    if (kind == DECL_RECORD) { /* record 头部由组件列表构成 */ }

    if (cur_is(ps, "<")) {
        int ts = ps->pos;
        if (!skip_angle_tokens(ps)) {
            fail(ps, "malformed type parameters");
            return 0;
        }
        cl->type_params = tokens_text(ps->t, ts, ps->pos);
        skip_annotations(ps);
    }
    if (kind == DECL_RECORD && cur_is(ps, "(")) {
        AstMethod tmp;
        memset(&tmp, 0, sizeof(tmp));
        parse_params(ps, &tmp);
        if (ps->failed) {
            free(tmp.name);
            free(tmp.type_params);
            free(tmp.annotations);
            for (int i = 0; i < tmp.param_count; i++) {
                free(tmp.params[i].name);
                free(tmp.params[i].annotations);
            }
            free(tmp.params);
            return 0;
        }
        cl->record_params = tmp.params;
        cl->record_param_count = tmp.param_count;
    }

    if (cur_is(ps, "extends")) {
        ps->pos++;
        if (kind == DECL_INTERFACE) {
            if (parse_iface_list(ps, cl) != 0) return 0;
        } else if (kind == DECL_CLASS) {
            char *sargs = NULL;
            char *sup = parse_type_name_parts(ps, &sargs);
            if (!sup) { free(sargs); fail(ps, "expected superclass type"); return 0; }
            cl->super_name = sup;
            cl->super_args = sargs;
        } else {
            fail(ps, "expected '{'");
            return 0;
        }
    }
    if (cur_is(ps, "implements")) {
        ps->pos++;
        if (kind == DECL_INTERFACE || kind == DECL_ANNOTATION) {
            fail(ps, "expected '{'");
            return 0;
        }
        if (parse_iface_list(ps, cl) != 0) return 0;
    }
    if (cur_is(ps, "permits")) {
        ps->pos++;
        for (;;) {
            char *pn = parse_type_name_raw(ps);
            if (!pn) {
                fail(ps, "expected permitted type name");
                return 0;
            }
            char **tmp = realloc(cl->permit_names,
                                 (size_t)(cl->permit_count + 1) * sizeof(char *));
            if (!tmp) { free(pn); fail(ps, "out of memory"); return 0; }
            cl->permit_names = tmp;
            cl->permit_names[cl->permit_count++] = pn;
            if (!accept(ps, ",")) break;
        }
    }
    if (!cur_is(ps, "{")) {
        fail(ps, kind == DECL_INTERFACE || kind == DECL_ANNOTATION
                     ? "missing interface body"
                     : (kind == DECL_ENUM ? "missing enum body"
                                          : "missing class body"));
        return 0;
    }
    return 1;
}

/* 成员位置出现的嵌套类型声明：当前位置在 class/interface/enum/record/@interface */
static void parse_nested_type_decl(Parser *ps, int kind, int is_static,
                                   int is_final, int is_abstract, int access,
                                   AstAnno **alist, int acount) {
    ps->pos++; /* class/interface/enum/record 或 '@'（@interface 时先吃 @） */
    if (kind == DECL_ANNOTATION) {
        if (!cur_is(ps, "interface")) {
            fail(ps, "expected 'interface' after '@'");
            return;
        }
        ps->pos++;
    }
    if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
        fail(ps, "expected type name");
        return;
    }
    const Token *id = &ps->t[ps->pos];
    char *name = dup_text(id->text);
    if (!name) { fail(ps, "out of memory"); return; }
    ps->pos++;
    AstClass *child = add_nested_class(ps, name, id->line, id->col);
    free(name);
    if (!child) { fail(ps, "out of memory"); return; }
    child->is_nested = 1;
    child->is_static_nested = is_static;
    /* JVM 类级 access_flags 只有 public / 包可见；protected 成员类型
       必须写 ACC_PUBLIC，否则跨包子类内嵌套类访问会 IllegalAccessError。 */
    if (access == AST_ACCESS_PUBLIC || access == AST_ACCESS_PROTECTED)
        child->nested_public = 1;
    child->is_final = is_final || kind == DECL_RECORD;
    if (!parse_type_header(ps, child, kind, child->name, child->line, child->col)) return;
    child->is_abstract = child->is_abstract || is_abstract;
    child->anno_list = alist;
    child->anno_count = acount;
    AstClass *outer = ps->current_class;
    ps->pos++; /* '{' */
    ps->current_class = child;
    if (kind == DECL_ENUM) parse_enum_body(ps, child);
    else parse_class_body(ps, child);
    if (!ps->failed) expect(ps, "}");
    ps->current_class = outer;
}

/* new X(...) { ... } / enum 常量类体：当前位置在 '{' */
static AstClass *parse_anonymous_body(Parser *ps, const char *base_name) {
    if (!cur_is(ps, "{")) return NULL;
    char aname[64];
    int idx = ps->current_class ? ps->current_class->nested_count + 1 : 1;
    snprintf(aname, sizeof(aname), "$anon%d", idx);
    AstClass *child = add_nested_class(ps, aname, cur_tok(ps)->line, cur_tok(ps)->col);
    if (!child) { fail(ps, "out of memory"); return NULL; }
    child->is_anonymous = 1;
    if (base_name) child->super_name = dup_text(base_name);
    AstClass *outer = ps->current_class;
    ps->pos++; /* '{' */
    ps->current_class = child;
    parse_class_body(ps, child);
    if (!ps->failed) expect(ps, "}");
    ps->current_class = outer;
    return child;
}

/* 解析一个类的成员表（'{' 之后到匹配的 '}' 之前） */
static void parse_class_body(Parser *ps, AstClass *cl) {
    while (!ps->failed && ps->pos < ps->n && !cur_is(ps, "}")) {
        if (accept(ps, ";")) continue;
        int before = ps->pos;
        int acount = 0;
        AstAnno **alist = NULL;
        char *anns = NULL;
        alist = parse_annos_both(ps, &anns, &acount);
        int is_static = 0;
        int is_abstract = 0;
        int is_default = 0;
        int is_final = 0;
        int is_synchronized = 0;
        int is_native = 0;
        int access = AST_ACCESS_PACKAGE;
        parse_modifiers(ps, &is_static, &access, &is_abstract, &is_default,
                        &is_final, &is_synchronized, &is_native);
        /* 初始化块：static { ... } 或 { ... }；保存 AST 供 sema/lower 合成
           <clinit> 或构造器前置代码，不能丢弃。 */
        if (cur_is(ps, "{")) {
            int bline = cur_tok(ps)->line;
            int bcol = cur_tok(ps)->col;
            free(anns);
            AstBlock blk = parse_block(ps);
            if (!ps->failed) {
                AstInitBlock **arr = is_static ? &cl->static_blocks
                                               : &cl->instance_blocks;
                int *cnt = is_static ? &cl->static_block_count
                                     : &cl->instance_block_count;
                AstInitBlock *nb = realloc(*arr,
                    (size_t)(*cnt + 1) * sizeof(*nb));
                if (!nb) {
                    free(blk.items);
                    fail(ps, "out of memory");
                    break;
                }
                *arr = nb;
                nb[*cnt].block = blk;
                nb[*cnt].before_field = cl->field_count;
                nb[*cnt].line = bline;
                nb[*cnt].col = bcol;
                (*cnt)++;
            }
            continue;
        }
        if (cl->is_interface && access == AST_ACCESS_PACKAGE) {
            access = AST_ACCESS_PUBLIC;
        }
        /* 成员嵌套类型；接口的成员类型隐式 public static（JLS 9.5），
           成员枚举/记录/接口/注解类型隐式 static（JLS 8.5.1 / 8.9 / 8.10）。 */
        if (cur_is(ps, "@") && tok_is(ps, ps->pos + 1, "interface")) {
            free(anns);
            parse_nested_type_decl(ps, DECL_ANNOTATION, 1, 0, 1, access, alist, acount);
            continue;
        }
        if (cur_is(ps, "class") || cur_is(ps, "interface") ||
            cur_is(ps, "enum") || cur_is(ps, "record")) {
            int kind = DECL_CLASS;
            if (cur_is(ps, "interface")) kind = DECL_INTERFACE;
            else if (cur_is(ps, "enum")) kind = DECL_ENUM;
            else if (cur_is(ps, "record")) kind = DECL_RECORD;
            int nested_static = is_static || cl->is_interface ||
                                kind != DECL_CLASS;
            free(anns);
            parse_nested_type_decl(ps, kind, nested_static, is_final,
                                   is_abstract, access, alist, acount);
            continue;
        }

        /* 接口成员隐式 public（JLS 9.3、9.4）：没写访问修饰符时补上 */
        if (cl->is_interface && access == AST_ACCESS_PACKAGE) {
            access = AST_ACCESS_PUBLIC;
        }

        /* 方法/构造器泛型类型参数 */
        char *type_params = NULL;
        if (cur_is(ps, "<")) {
            int ts = ps->pos;
            if (!skip_angle_tokens(ps)) {
                fail(ps, "malformed type parameters");
                free(anns);
                break;
            }
            type_params = tokens_text(ps->t, ts, ps->pos);
            skip_annotations(ps);
        }

        /* 构造器：名字与类名相同且紧跟 '('（JLS 8.8）；record 紧凑构造器紧跟 '{' */
        int compact_ctor = 0;
        if (ps->pos < ps->n && ps->t[ps->pos].kind == TK_IDENT &&
            strcmp(ps->t[ps->pos].text, cl->name) == 0 &&
            (tok_is(ps, ps->pos + 1, "(") ||
             (cl->is_record && tok_is(ps, ps->pos + 1, "{")))) {
            compact_ctor = tok_is(ps, ps->pos + 1, "{");
            const Token *id = &ps->t[ps->pos];
            if (cl->is_interface) {
                fail_at(ps, id->line, id->col,
                        "invalid method declaration; return type required");
                free(anns); free(type_params);
                break;
            }
            if (is_static) {
                fail_at(ps, id->line, id->col, "constructor cannot be static");
                free(anns); free(type_params);
                break;
            }
            if (is_native) {
                fail_at(ps, id->line, id->col, "modifier native not allowed here");
                free(anns); free(type_params);
                break;
            }
            AstMethod *methods = realloc(cl->methods,
                                         (size_t)(cl->method_count + 1) * sizeof(*methods));
            if (!methods) {
                free(anns); free(type_params);
                fail(ps, "out of memory");
                break;
            }
            cl->methods = methods;
            AstMethod *m = &cl->methods[cl->method_count++];
            memset(m, 0, sizeof(*m));
            m->name = dup_text("<init>");
            if (!m->name) { free(anns); free(type_params); fail(ps, "out of memory"); break; }
            m->line = id->line;
            m->col = id->col;
            m->return_type = ast_ty_builtin(AST_TY_VOID);
            m->is_static = 0;
            m->is_ctor = 1;
            m->access = access;
            m->annotations = anns;
            fixup_leading_type_paths(alist, acount, 0);
            m->anno_list = alist;
            m->anno_count = acount;
            m->type_params = type_params;
            m->is_compact_ctor = compact_ctor;
            ps->pos++; /* 构造器名 */
            if (!compact_ctor) {
                parse_params(ps, m);
                if (ps->failed) break;
                parse_throws(ps, m);
                if (ps->failed) break;
            }
            m->body = parse_block(ps);
            continue;
        }

        AstTypeRef ty;
        if (!parse_type(ps, &ty)) {
            if (ps->failed) { free(anns); free(type_params); break; }
            free(anns); free(type_params);
            ps->pos = before + 1;
            continue;
        }
        if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
            fail(ps, "expected member name");
            free(anns); free(type_params);
            break;
        }

        const char *name = ps->t[ps->pos].text;
        int name_line = ps->t[ps->pos].line;
        int name_col = ps->t[ps->pos].col;
        ps->pos++;
        /* C 风格数组后缀：int a[] */
        int post_dims = 0;
        while (cur_is(ps, "[")) {
            int save = ps->pos;
            ps->pos++;
            skip_annotations(ps);
            if (!accept(ps, "]")) { ps->pos = save; break; }
            post_dims++;
        }
        if (post_dims > 0) ty = type_with_dims(ty, post_dims);
        /* 成员声明的 TYPE_USE：前导注解按类型顶层数组维度补路径，
           parse_type 收集的类型内部注解合并到同一 anno_list。 */
        prepend_array_dims_to_sink(ps, post_dims);
        fixup_leading_type_paths(alist, acount, ty_array_dims(ty));
        alist = merge_type_annos(ps, alist, &acount);

        /* 方法 / 注解元素 */
        if (tok_is(ps, ps->pos, "(")) {
            AstMethod *methods = realloc(cl->methods,
                                         (size_t)(cl->method_count + 1) * sizeof(*methods));
            if (!methods) { free(anns); free(type_params); fail(ps, "out of memory"); break; }
            cl->methods = methods;
            AstMethod *m = &cl->methods[cl->method_count++];
            memset(m, 0, sizeof(*m));
            m->name = dup_text(name);
            if (!m->name) { free(anns); free(type_params); fail(ps, "out of memory"); break; }
            m->line = name_line;
            m->col = name_col;
            m->return_type = ty;
            m->is_static = is_static;
            m->is_synchronized = is_synchronized;
            m->access = access;
            m->annotations = anns;
            m->anno_list = alist;
            m->anno_count = acount;
            m->type_params = type_params;
            anns = NULL;
            type_params = NULL;

            parse_params(ps, m);
            if (ps->failed) break;
            /* 旧式方法返回数组后缀：int m()[] */
            while (cur_is(ps, "[")) {
                int save = ps->pos;
                ps->pos++;
                skip_annotations(ps);
                if (!accept(ps, "]")) { ps->pos = save; break; }
            }
            parse_throws(ps, m);
            if (ps->failed) break;

            /* 注解类型元素默认值：String value() default "x"; */
            if (cl->is_annotation && cur_is(ps, "default")) {
                ps->pos++;
                m->default_value = parse_anno_value(ps);
                if (ps->failed || !m->default_value) break;
                m->is_abstract = 1;
                expect(ps, ";");
                continue;
            }

            /* 修饰符组合与接口成员限制（JLS 8.4.3、9.3、9.4） */
            if (is_static && is_abstract) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: abstract and static");
                break;
            }
            if (is_abstract && access == AST_ACCESS_PRIVATE) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: abstract and private");
                break;
            }
            if (is_default && access == AST_ACCESS_PRIVATE) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: private and default");
                break;
            }
            if (cl->is_interface && access == AST_ACCESS_PROTECTED) {
                fail_at(ps, m->line, m->col,
                        "modifier protected not allowed here");
                break;
            }
            if (cl->is_interface && is_final) {
                fail_at(ps, m->line, m->col, "modifier final not allowed here");
                break;
            }
            if (is_abstract && is_native) {
                fail_at(ps, m->line, m->col,
                        "illegal combination of modifiers: abstract and native");
                break;
            }
            if (is_native && cl->is_interface) {
                fail_at(ps, m->line, m->col, "modifier native not allowed here");
                break;
            }
            if (tok_is(ps, ps->pos, ";")) {
                if (is_default) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
                }
                if (is_native) {
                    ps->pos++;
                    m->is_native = 1;
                    continue;
                }
                if (cl->is_interface && access == AST_ACCESS_PRIVATE) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
                }
                if (!cl->is_interface && !is_abstract) {
                    fail_at(ps, m->line, m->col,
                            "missing method body, or declare abstract");
                    break;
                }
                ps->pos++;
                m->is_abstract = 1;
                continue;
            }
            if (is_abstract) {
                fail_at(ps, m->line, m->col,
                        cl->is_interface
                            ? "interface abstract methods cannot have body"
                            : "abstract methods cannot have a body");
                break;
            }
            if (is_native) {
                fail_at(ps, m->line, m->col, "native methods cannot have a body");
                break;
            }
            if (cl->is_interface && !is_default && !is_static &&
                access != AST_ACCESS_PRIVATE) {
                fail_at(ps, m->line, m->col,
                        "interface abstract methods cannot have body");
                break;
            }
            m->is_default = is_default;
            m->body = parse_block(ps);
            continue;
        }

        if (type_params) {
            fail(ps, "type parameters are only allowed on methods or constructors");
            free(type_params);
            free(anns);
            break;
        }
        if (ty.kind == AST_TY_VOID) {
            fail_at(ps, name_line, name_col, "field type cannot be void");
            free(anns);
            break;
        }
        if (cl->is_interface && access == AST_ACCESS_PRIVATE) {
            fail_at(ps, name_line, name_col, "modifier private not allowed here");
            free(anns);
            break;
        }
        if (cl->is_interface && access == AST_ACCESS_PROTECTED) {
            fail_at(ps, name_line, name_col, "modifier protected not allowed here");
            free(anns);
            break;
        }

        /* 字段声明：支持 int a = 1, b[] = {2, 3}; 多声明符 */
        const char *cur_name = name;
        int cur_line = name_line;
        int cur_col = name_col;
        AstTypeRef cur_ty = ty;
        for (;;) {
            AstField *fields = realloc(cl->fields,
                                       (size_t)(cl->field_count + 1) * sizeof(*fields));
            if (!fields) { free(anns); fail(ps, "out of memory"); break; }
            cl->fields = fields;
            AstField *f = &cl->fields[cl->field_count++];
            memset(f, 0, sizeof(*f));
            f->name = dup_text(cur_name);
            if (!f->name) { free(anns); fail(ps, "out of memory"); break; }
            f->line = cur_line;
            f->col = cur_col;
            f->type = cur_ty;
            f->is_static = cl->is_interface ? 1 : is_static;
            f->is_final = cl->is_interface ? 1 : is_final;
            f->access = access;
            f->annotations = anns;
            f->anno_list = alist;
            f->anno_count = acount;
            anns = NULL;
            f->init = NULL;
            if (accept(ps, "=")) {
                f->init = parse_expr(ps);
                if (!f->init) break;
            }
            if (!accept(ps, ",")) break;
            if (ps->pos >= ps->n || ps->t[ps->pos].kind != TK_IDENT) {
                fail(ps, "expected field name");
                break;
            }
            cur_name = ps->t[ps->pos].text;
            cur_line = ps->t[ps->pos].line;
            cur_col = ps->t[ps->pos].col;
            ps->pos++;
            cur_ty = ty;
            int extra_dims = 0;
            while (cur_is(ps, "[")) {
                int save = ps->pos;
                ps->pos++;
                skip_annotations(ps);
                if (!accept(ps, "]")) { ps->pos = save; break; }
                extra_dims++;
            }
            if (extra_dims > 0) cur_ty = type_with_dims(ty, extra_dims);
        }
        free(anns);
        if (ps->failed) break;
        expect(ps, ";");
    }
}
/* 往 cl 的父接口列表追加一个名字 */
static int add_iface_name(AstClass *cl, const char *name) {
    char **tmp = realloc(cl->ifaces, (size_t)(cl->iface_count + 1) * sizeof(*tmp));
    if (!tmp) return -1;
    cl->ifaces = tmp;
    cl->ifaces[cl->iface_count] = dup_text(name);
    if (!cl->ifaces[cl->iface_count]) return -1;
    cl->iface_count++;
    return 0;
}

/* 逗号分隔的类型列表：A, B<C>, pkg.D */
static int parse_iface_list(Parser *ps, AstClass *cl) {
    int any = 0;
    while (!ps->failed && ps->pos < ps->n) {
        skip_annotations(ps);
        if (cur_is(ps, "{") || cur_is(ps, "permits")) break;
        char *args = NULL;
        char *qn = parse_type_name_parts(ps, &args);
        if (!qn) { free(args); break; }
        if (add_iface_name(cl, qn) != 0) {
            free(qn);
            free(args);
            fail(ps, "out of memory");
            return -1;
        }
        free(qn);
        if (cl->iface_args) {
            char **grown = realloc(cl->iface_args,
                                   (size_t)cl->iface_count * sizeof(char *));
            if (!grown) { free(args); fail(ps, "out of memory"); return -1; }
            cl->iface_args = grown;
            cl->iface_args[cl->iface_count - 1] = NULL;
        }
        if (args) {
            if (!cl->iface_args) {
                cl->iface_args = calloc((size_t)cl->iface_count, sizeof(char *));
                if (!cl->iface_args) {
                    free(args);
                    fail(ps, "out of memory");
                    return -1;
                }
            }
            cl->iface_args[cl->iface_count - 1] = args;
        }
        any = 1;
        if (!accept(ps, ",")) break;
    }
    if (!any) {
        fail(ps, "expected type name");
        return -1;
    }
    return 0;
}

int parse_program(const Token *t, int n, const char *src_name, AstProgram *p) {
    memset(p, 0, sizeof(*p));
    p->src_name = src_name ? src_name : "<input>";
    Parser ps;
    memset(&ps, 0, sizeof(ps));
    ps.t = t;
    ps.n = n;
    ps.pos = 0;
    ps.src_name = p->src_name;
    ps.p = p;
    ps.current_class = NULL;
    ps.stop_at_arrow = 0;
    ps.in_for_header = 0;
    ps.silent = 0;
    ps.failed = 0;

    /* package 声明（JLS 7.3）：前面允许包注解（package-info.java） */
    ps.pos = 0;
    skip_annotations(&ps);
    if (cur_is(&ps, "package")) {
        const Token *pkgtok = cur_tok(&ps);
        ps.pos++;
        char buf[256];
        size_t at = 0;
        buf[0] = 0;
        int any = 0;
        while (ps.pos < ps.n && ps.t[ps.pos].kind == TK_IDENT) {
            const char *seg = ps.t[ps.pos].text;
            size_t len = strlen(seg);
            if (at + len + 2 >= sizeof(buf)) {
                fail_at(&ps, ps.t[ps.pos].line, ps.t[ps.pos].col, "package name too long");
                return -1;
            }
            if (at > 0) buf[at++] = '/';
            memcpy(buf + at, seg, len);
            at += len;
            buf[at] = 0;
            any = 1;
            ps.pos++;
            if (ps.pos < ps.n && tok_is(&ps, ps.pos, ".")) {
                ps.pos++;
                continue;
            }
            break;
        }
        if (!any) {
            fail_at(&ps, pkgtok->line, pkgtok->col,
                    "expected package name");
            return -1;
        }
        if (!accept(&ps, ";")) {
            const Token *e = ps.pos > 0 ? &ps.t[ps.pos - 1] : pkgtok;
            fail_at(&ps, e->line, e->col,
                    "expected ';' after package declaration");
            return -1;
        }
        p->pkg = dup_text(buf);
        if (!p->pkg) {
            fail_at(&ps, pkgtok->line, pkgtok->col, "out of memory");
            return -1;
        }
    } else {
        ps.pos = 0;
    }
    int h = ps.pos;

    /* import 声明（JLS 7.5）：支持 static 单成员/按需导入 */
    while (h < n && t[h].kind == TK_IDENT && strcmp(t[h].text, "import") == 0) {
        const Token *imp = &t[h];
        ps.pos = h + 1;
        int is_static = accept(&ps, "static");
        char name[512];
        size_t at = 0;
        name[0] = 0;
        int is_wildcard = 0;
        for (;;) {
            if (ps.pos >= ps.n || ps.t[ps.pos].kind != TK_IDENT) {
                fail_at(&ps, imp->line, imp->col,
                        "expected identifier in import declaration");
                return -1;
            }
            const char *seg = ps.t[ps.pos].text;
            size_t len = strlen(seg);
            if (at + len + 2 >= sizeof(name)) {
                fail_at(&ps, ps.t[ps.pos].line, ps.t[ps.pos].col,
                        "import name too long");
                return -1;
            }
            if (at > 0) name[at++] = '.';
            memcpy(name + at, seg, len);
            at += len;
            name[at] = 0;
            ps.pos++;
            if (!accept(&ps, ".")) break;
            if (accept(&ps, "*")) {
                is_wildcard = 1;
                break;
            }
        }
        if (!accept(&ps, ";")) {
            fail_at(&ps, imp->line, imp->col,
                    "expected ';' after import declaration");
            return -1;
        }
        AstImport *arr = realloc(p->imports,
                                 (size_t)(p->import_count + 1) * sizeof(*arr));
        if (!arr) {
            fail_at(&ps, imp->line, imp->col, "out of memory");
            return -1;
        }
        p->imports = arr;
        AstImport *im = &p->imports[p->import_count];
        memset(im, 0, sizeof(*im));
        im->name = dup_text(name);
        if (!im->name) {
            fail_at(&ps, imp->line, imp->col, "out of memory");
            return -1;
        }
        im->is_wildcard = is_wildcard;
        im->is_static = is_static;
        im->line = imp->line;
        im->col = imp->col;
        p->import_count++;
        h = ps.pos;
    }
    ps.pos = h;

    /* import 只能出现在类型声明之前 */
    {
        int depth = 0;
        for (int k = h; k < n; k++) {
            if (t[k].kind == TK_LITERAL || t[k].kind == TK_EOF) continue;
            if (strcmp(t[k].text, "{") == 0) depth++;
            else if (strcmp(t[k].text, "}") == 0) {
                if (depth > 0) depth--;
            } else if (depth == 0 && t[k].kind == TK_IDENT &&
                       strcmp(t[k].text, "import") == 0) {
                fail_at(&ps, t[k].line, t[k].col,
                        "import declaration must appear before type declarations");
                return -1;
            }
        }
    }

    /* 第 0 遍：收集所有顶层类型声明（含 record / @interface / sealed），
       支持前向引用；记录每个类体的起止位置。 */
    int *body_start = NULL;
    int *body_end = NULL;
    int body_cap = 0;
    while (ps.pos < n && t[ps.pos].kind != TK_EOF && !ps.failed) {
        if (accept(&ps, ";")) continue;
        int before = ps.pos;
        int ccount = 0;
        AstAnno **clist = NULL;
        char *anns = NULL;
        clist = parse_annos_both(&ps, &anns, &ccount);
        int is_public = 0, is_abstract = 0, is_final = 0, is_sealed = 0;
        for (;;) {
            skip_annotations(&ps);
            if (cur_is(&ps, "non") && tok_is(&ps, ps.pos + 1, "-") &&
                tok_is(&ps, ps.pos + 2, "sealed")) {
                ps.pos += 3;
                continue;
            }
            if (cur_is(&ps, "public")) is_public = 1;
            else if (cur_is(&ps, "abstract")) is_abstract = 1;
            else if (cur_is(&ps, "final")) is_final = 1;
            else if (cur_is(&ps, "sealed")) is_sealed = 1;
            else if (cur_is(&ps, "strictfp")) { /* 忽略 */ }
            else break;
            ps.pos++;
        }
        int kind = 0;
        const Token *kw = cur_tok(&ps);
        if (cur_is(&ps, "@") && tok_is(&ps, ps.pos + 1, "interface")) {
            kind = DECL_ANNOTATION;
            ps.pos += 2;
        } else if (cur_is(&ps, "class")) {
            kind = DECL_CLASS;
            ps.pos++;
        } else if (cur_is(&ps, "interface")) {
            kind = DECL_INTERFACE;
            ps.pos++;
        } else if (cur_is(&ps, "enum")) {
            kind = DECL_ENUM;
            ps.pos++;
        } else if (cur_is(&ps, "record")) {
            kind = DECL_RECORD;
            ps.pos++;
        } else {
            free(anns);
            if (before == ps.pos) ps.pos++;
            fail_at(&ps, kw->line, kw->col, "expected type declaration");
            break;
        }
        if (ps.pos >= ps.n || ps.t[ps.pos].kind != TK_IDENT) {
            free(anns);
            fail_at(&ps, kw->line, kw->col, "expected type name");
            break;
        }
        const Token *id = &ps.t[ps.pos];
        char *tname = dup_text(id->text);
        ps.pos++;
        if (!tname) { free(anns); fail(&ps, "out of memory"); break; }
        if (ast_find_class(p, tname) != NULL) {
            fail_at(&ps, kw->line, kw->col, "duplicate class definition");
            free(tname); free(anns);
            break;
        }
        if (kind == DECL_INTERFACE && is_final) {
            fail_at(&ps, kw->line, kw->col,
                    "illegal combination of modifiers: interface and final");
            free(tname); free(anns);
            break;
        }
        if (kind == DECL_ENUM && is_abstract) {
            fail_at(&ps, kw->line, kw->col,
                    "illegal combination of modifiers: enum and abstract");
            free(tname); free(anns);
            break;
        }
        AstClass *classes = realloc(p->classes,
                                    (size_t)(p->class_count + 1) * sizeof(*classes));
        if (!classes) {
            fail_at(&ps, kw->line, kw->col, "out of memory");
            free(tname); free(anns);
            break;
        }
        p->classes = classes;
        AstClass *cl = &p->classes[p->class_count];
        memset(cl, 0, sizeof(*cl));
        cl->is_nested = 0;
        if (!parse_type_header(&ps, cl, kind, tname, kw->line, kw->col)) {
            free(tname); free(anns);
            break;
        }
        free(tname);
        cl->is_public = is_public;
        cl->is_abstract = cl->is_abstract || is_abstract;
        cl->is_sealed = is_sealed;
        cl->is_final = is_final || kind == DECL_RECORD;
        cl->annotations = anns;
        cl->anno_list = clist;
        cl->anno_count = ccount;
        p->class_count++;

        /* 匹配类体花括号，保存起止位置 */
        int brace = ps.pos;
        int depth = 0;
        int close = -1;
        for (int k = brace; k < n && t[k].kind != TK_EOF; k++) {
            if (t[k].kind == TK_LITERAL) continue;
            if (strcmp(t[k].text, "{") == 0) depth++;
            else if (strcmp(t[k].text, "}") == 0) {
                depth--;
                if (depth == 0) { close = k; break; }
            }
        }
        if (close < 0) {
            fail_at(&ps, kw->line, kw->col,
                    kind == DECL_INTERFACE || kind == DECL_ANNOTATION
                        ? "missing interface body"
                        : (kind == DECL_ENUM ? "missing enum body"
                                             : "missing class body"));
            break;
        }
        if (p->class_count > body_cap) {
            int cap = body_cap ? body_cap * 2 : 4;
            int *nb = realloc(body_start, (size_t)cap * sizeof(int));
            int *ne = realloc(body_end, (size_t)cap * sizeof(int));
            if (!nb || !ne) {
                free(nb ? nb : body_start);
                free(ne ? ne : body_end);
                body_start = body_end = NULL;
                body_cap = 0;
                fail_at(&ps, kw->line, kw->col, "out of memory");
                break;
            }
            body_start = nb;
            body_end = ne;
            body_cap = cap;
        }
        body_start[p->class_count - 1] = brace + 1;
        body_end[p->class_count - 1] = close;
        ps.pos = close + 1;
    }

    /* 第 1 遍：解析每个类体；嵌套类型在 parse_class_body 内递归处理 */
    for (int c = 0; c < p->class_count && !ps.failed; c++) {
        ps.pos = body_start[c];
        ps.current_class = &p->classes[c];
        if (p->classes[c].is_enum) parse_enum_body(&ps, &p->classes[c]);
        else parse_class_body(&ps, &p->classes[c]);
        if (ps.failed) break;
        if (!cur_is(&ps, "}")) {
            fail(&ps, "expected '}'");
            break;
        }
        ps.pos = body_end[c] + 1;
        ps.current_class = NULL;
    }
    free(body_start);
    free(body_end);
    if (ps.failed) return -1;

    /* 把成员/局部/匿名嵌套类型从 AstClass.nested 提升为编译单元类表中的独立
       二进制类：Outer$Inner / Outer$Local / Outer$$anonN。子类递归处理。 */
    for (int i = 0; i < p->class_count; i++) {
        int nkids = p->classes[i].nested_count;
        AstClass *kids = p->classes[i].nested;
        if (nkids <= 0 || !kids) continue;
        p->classes[i].nested = NULL;
        p->classes[i].nested_count = 0;
        char *outer = dup_text(p->classes[i].name);
        if (!outer) { free(kids); return -1; }
        for (int k = 0; k < nkids; k++) {
            char full[512];
            snprintf(full, sizeof(full), "%s$%s", outer,
                     kids[k].name ? kids[k].name : "Anon");
            free(kids[k].name);
            kids[k].name = dup_text(full);
            if (!kids[k].name) { free(outer); free(kids); return -1; }
            if (1) {
                free(kids[k].outer_name);
                kids[k].outer_name = dup_text(outer);
                if (!kids[k].outer_name) { free(outer); free(kids); return -1; }
            }
            /* 同名局部类冲突时追加编号，保证二进制类名唯一 */
            int dup = 0;
            for (int j = 0; j < p->class_count; j++) {
                if (p->classes[j].name && strcmp(p->classes[j].name, kids[k].name) == 0) {
                    dup = 1;
                    break;
                }
            }
            if (dup) {
                for (int seq = 2;; seq++) {
                    char alt[540];
                    snprintf(alt, sizeof(alt), "%s$%d", full, seq);
                    free(kids[k].name);
                    kids[k].name = dup_text(alt);
                    if (!kids[k].name) { free(outer); free(kids); return -1; }
                    int clash = 0;
                    for (int j = 0; j < p->class_count; j++) {
                        if (p->classes[j].name && strcmp(p->classes[j].name, kids[k].name) == 0) {
                            clash = 1;
                            break;
                        }
                    }
                    if (!clash) break;
                }
            }
            AstClass *nc = realloc(p->classes,
                                   (size_t)(p->class_count + 1) * sizeof(*nc));
            if (!nc) { free(outer); free(kids); return -1; }
            p->classes = nc;
            p->classes[p->class_count++] = kids[k];
        }
        free(kids);
        free(outer);
    }
    return 0;
}
