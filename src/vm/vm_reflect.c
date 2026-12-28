#include "vm_internal.h"

int reflect_new_array(Vm *vm, const char *cls_name, int32_t len) {
    if (len < 0 || !cls_name) return -1;
    const char *prim_map = NULL;
    if (strcmp(cls_name, "boolean") == 0) prim_map = "Z";
    else if (strcmp(cls_name, "byte") == 0) prim_map = "B";
    else if (strcmp(cls_name, "char") == 0) prim_map = "C";
    else if (strcmp(cls_name, "short") == 0) prim_map = "S";
    else if (strcmp(cls_name, "int") == 0) prim_map = "I";
    else if (strcmp(cls_name, "long") == 0) prim_map = "J";
    else if (strcmp(cls_name, "float") == 0) prim_map = "F";
    else if (strcmp(cls_name, "double") == 0) prim_map = "D";
    if (prim_map) cls_name = prim_map;
    if (strlen(cls_name) == 1) {
        ObjKind k = OBJ_INT_ARRAY;
        switch (cls_name[0]) {
            case 'Z': k = OBJ_BYTE_ARRAY; break;
            case 'B': k = OBJ_BYTE_ARRAY; break;
            case 'C': k = OBJ_CHAR_ARRAY; break;
            case 'S': k = OBJ_SHORT_ARRAY; break;
            case 'I': k = OBJ_INT_ARRAY; break;
            case 'J': k = OBJ_LONG_ARRAY; break;
            case 'F': k = OBJ_FLOAT_ARRAY; break;
            case 'D': k = OBJ_DOUBLE_ARRAY; break;
            default: return -1;
        }
        int h = heap_alloc(vm, k);
        if (h < 0) return -1;
        Obj *o = &(*heap_at(vm, h));
        o->length = len;
        size_t n = (size_t)(len > 0 ? len : 1);
        if (k == OBJ_LONG_ARRAY) o->longs = calloc(n, sizeof(int64_t));
        else if (k == OBJ_FLOAT_ARRAY) o->floats = calloc(n, sizeof(float));
        else if (k == OBJ_DOUBLE_ARRAY) o->doubles = calloc(n, sizeof(double));
        else o->ints = calloc(n, sizeof(int32_t));
        if (!o->longs && !o->floats && !o->doubles && !o->ints) return -1;
        return h;
    }
    int is_string = strcmp(cls_name, "java/lang/String") == 0;
    int h = heap_alloc(vm, is_string ? OBJ_STRING_ARRAY : OBJ_REF_ARRAY);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->length = len;
    if (!is_string) {
        o->elem_kind = cls_name[0] == '[' ? OBJ_REF_ARRAY : OBJ_INSTANCE;
        /* 与 anewarray 一致：组件本身是数组时 elem_cls 保存其完整二进制名（含 '['） */
        o->elem_cls = vm_dup_str(cls_name);
        if (!o->elem_cls) return -1;
    }
    o->refs = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int32_t i = 0; i < len; i++) o->refs[i] = -1;
    return h;
}

static char *array_component_descriptor(Vm *vm, const char *cls_name) {
    if (!cls_name) return NULL;
    const char *prim = NULL;
    if (strcmp(cls_name, "boolean") == 0) prim = "Z";
    else if (strcmp(cls_name, "byte") == 0) prim = "B";
    else if (strcmp(cls_name, "char") == 0) prim = "C";
    else if (strcmp(cls_name, "short") == 0) prim = "S";
    else if (strcmp(cls_name, "int") == 0) prim = "I";
    else if (strcmp(cls_name, "long") == 0) prim = "J";
    else if (strcmp(cls_name, "float") == 0) prim = "F";
    else if (strcmp(cls_name, "double") == 0) prim = "D";
    if (prim) return vm_dup_str(prim);
    if (cls_name[0] == '[') return vm_dup_str(cls_name);

    size_t n = strlen(cls_name) + 3;
    char *desc = malloc(n);
    if (!desc) return NULL;
    snprintf(desc, n, "L%s;", cls_name);
    return desc;
}

int reflect_new_multi_array(Vm *vm, const char *cls_name,
                                   const int32_t *dims, int ndims) {
    if (!cls_name || !dims || ndims < 1 || ndims > 255 || dims[0] < 0) return -1;
    if (ndims == 1) return reflect_new_array(vm, cls_name, dims[0]);

    char *component_desc = array_component_descriptor(vm, cls_name);
    if (!component_desc) return -1;
    size_t outer_len = strlen(component_desc) + 2;
    char *outer_desc = malloc(outer_len);
    if (!outer_desc) {
        free(component_desc);
        return -1;
    }
    outer_desc[0] = '[';
    snprintf(outer_desc + 1, outer_len - 1, "%s", component_desc);

    int outer_h = reflect_new_array(vm, outer_desc, dims[0]);
    free(outer_desc);
    free(component_desc);
    if (outer_h < 0) return -1;

    Obj *outer = heap_get(vm, outer_h);
    if (!outer || !outer->refs) return -1;
    for (int32_t i = 0; i < dims[0]; i++) {
        int child_h = reflect_new_multi_array(vm, cls_name, dims + 1, ndims - 1);
        if (child_h < 0) return -1;
        outer->refs[i] = child_h;
    }
    return outer_h;
}

int object_clone(Vm *vm, Value recv) {
    if (recv.kind != VAL_REF) return -1;
    Obj *o = heap_get(vm, recv.data);
    if (!o) return -1;
    int h = heap_alloc(vm, (ObjKind)o->kind);
    if (h < 0) return -1;
    Obj *c = &(*heap_at(vm, h));
    c->kind = o->kind;
    c->length = o->length;
    c->inst_class = o->inst_class;
    if (o->text) {
        c->text = vm_dup_str(o->text);
        c->text_owned = 1;
    }
    if (o->elem_cls) c->elem_cls = vm_dup_str(o->elem_cls);
    c->elem_kind = o->elem_kind;
    c->slot_count = o->slot_count;
    if (o->kind == OBJ_INSTANCE && o->slots && o->slot_count > 0) {
        size_t bsz = (size_t)o->slot_count * sizeof(ClValue);
        c->slots = (ClValue *)vm_arena_alloc(vm, bsz);
        if (!c->slots) return -1;
        memcpy(c->slots, o->slots, bsz);
    }
    size_t n = (size_t)(o->length > 0 ? o->length : 1);
    if (o->ints) {
        size_t esz = sizeof(int32_t);
        if (o->kind == OBJ_LONG_ARRAY) esz = sizeof(int64_t);
        else if (o->kind == OBJ_DOUBLE_ARRAY) esz = sizeof(double);
        else if (o->kind == OBJ_FLOAT_ARRAY) esz = sizeof(float);
        c->ints = malloc(n * esz);
        if (c->ints) memcpy(c->ints, o->ints, n * esz);
    }
    return h;
}


int vm_find_main_class_obj(Vm *vm) {
    for (int i = vm->frame_count - 1; i >= 0; i--) {
        Frame *fr = &vm->frames[i];
        if (!fr->method || !fr->clazz || !fr->owner) continue;
        const char *mn = cf_utf8(fr->clazz, fr->method->name_index);
        if (mn && strcmp(mn, "main") == 0 && fr->owner->name)
            return intern_class_obj(vm, fr->owner->name);
    }
    return -1;
}

int exec_loop(Vm *vm, int min_frames);

/* ===== 泛型签名（Signature 属性）解析：生成实现 java.lang.reflect.Type 的 VM 轻量对象 =====
   OBJ_GTYPE.native_aux 区分子类：
     1=ParameterizedType  native_fd=raw Class 句柄, native_handle=owner Type 句柄(-1 无), refs/length=实际类型参数
     2=GenericArrayType   refs[0]=组件类型句柄
     3=WildcardType       refs=上界数组后接 lower 界, length=总数, native_fd=上界个数
     4=TypeVariable       text=名称, refs/length=上界数组, native_fd=泛型声明句柄(-1 无)
   text 同时保存规范类型字符串，用于 toString/getTypeName/equals/hashCode。 */
typedef struct { const char *s; size_t pos, len; Vm *vm; int err; int decl_h; } GSig;
int make_param_types_array(Vm *vm, const char *desc);
int desc_return_to_class_name(const char *desc, char *buf, size_t cap);
int param_desc_at(const char *desc, int idx, char *out, size_t cap);

static int gtype_class_text_to_typename(const char *t, char *buf, size_t cap) {
    if (!t) { snprintf(buf, cap, "?"); return 0; }
    if (csg_prim_class_name(t)) {
        snprintf(buf, cap, "%s", t); return 0;
    }
    if (t[0] == '[') {
        const char *d = t;
        int dims = 0;
        while (*d == '[') { dims++; d++; }
        char inner[768];
        if (*d == 'L') {
            const char *e = strchr(d, ';');
            size_t n = e ? (size_t)(e - d - 1) : strlen(d + 1);
            if (n >= sizeof(inner)) n = sizeof(inner) - 1;
            size_t w = 0;
            for (size_t i = 0; i < n && w + 1 < sizeof(inner); i++) inner[w++] = d[1 + i] == '/' ? '.' : d[1 + i];
            inner[w] = 0;
        } else {
            char one[3] = { *d, 0, 0 };
            char cb[16];
            desc_to_class_name(one, cb, sizeof(cb));
            snprintf(inner, sizeof(inner), "%s", cb);
        }
        snprintf(buf, cap, "%s", inner);
        size_t l = strlen(buf);
        for (int i = 0; i < dims && l + 3 < cap; i++) { buf[l++] = '['; buf[l++] = ']'; buf[l] = 0; }
        return 0;
    }
    size_t w = 0;
    for (const char *p = t; *p && w + 1 < cap; p++) buf[w++] = (*p == '/') ? '.' : *p;
    buf[w] = 0;
    return 0;
}

static int gtype_type_string(Vm *vm, int h, char *buf, size_t cap) {
    if (h < 0) { snprintf(buf, cap, "?"); return 0; }
    Obj *o = heap_get(vm, h);
    if (!o) { snprintf(buf, cap, "?"); return 0; }
    if (o->kind == OBJ_CLASS) return gtype_class_text_to_typename(o->text, buf, cap);
    if (o->kind == OBJ_GTYPE && o->text) { snprintf(buf, cap, "%s", o->text); return 0; }
    if (strcmp("java/lang/Object", o->text ? o->text : "") == 0) { snprintf(buf, cap, "java.lang.Object"); return 0; }
    snprintf(buf, cap, "%s", o->text ? o->text : "?");
    return 0;
}

static int gtype_new_simple(Vm *vm, int subtype, const char *text) {
    int h = heap_alloc(vm, OBJ_GTYPE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_aux = subtype;
    o->native_fd = -1;
    o->native_handle = -1;
    o->text = vm_dup_str(text ? text : "?");
    if (!o->text) return -1;
    o->text_owned = 1;
    return h;
}

static int gtype_new_param(Vm *vm, int raw_h, int owner_h, const int *args, int n) {
    Obj *ro = heap_get(vm, raw_h);
    char rn[768];
    gtype_class_text_to_typename(ro ? ro->text : NULL, rn, sizeof(rn));
    char tb[2048];
    size_t w = 0;
    w += (size_t)snprintf(tb + w, w < sizeof(tb) ? sizeof(tb) - w : 0, "%s<", rn);
    for (int i = 0; i < n && w + 2 < sizeof(tb); i++) {
        char ab[768];
        gtype_type_string(vm, args[i], ab, sizeof(ab));
        w += (size_t)snprintf(tb + w, w < sizeof(tb) ? sizeof(tb) - w : 0, "%s%s", i ? "," : "", ab);
    }
    if (w + 1 < sizeof(tb)) { tb[w++] = '>'; tb[w] = 0; }
    int h = gtype_new_simple(vm, GT_PARAM, tb);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_fd = raw_h;
    o->native_handle = owner_h;
    o->length = n;
    o->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int i = 0; i < n; i++) o->refs[i] = args[i];
    return h;
}

static int gtype_new_array(Vm *vm, int comp_h) {
    char cb[768], tb[800];
    gtype_type_string(vm, comp_h, cb, sizeof(cb));
    snprintf(tb, sizeof(tb), "%s[]", cb);
    int h = gtype_new_simple(vm, GT_ARRAY, tb);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->length = 1;
    o->refs = malloc(sizeof(int32_t));
    if (!o->refs) return -1;
    o->refs[0] = comp_h;
    return h;
}

static int gtype_new_wildcard(Vm *vm, int *upper, int nu, int *lower, int nl) {
    char ub[768] = "java.lang.Object", lb[768] = "";
    if (nu > 0) gtype_type_string(vm, upper[0], ub, sizeof(ub));
    if (nl > 0) gtype_type_string(vm, lower[0], lb, sizeof(lb));
    char tb[1600];
    if (nl > 0) snprintf(tb, sizeof(tb), "? super %s", lb);
    else if (strcmp(ub, "java.lang.Object") == 0) snprintf(tb, sizeof(tb), "?");
    else snprintf(tb, sizeof(tb), "? extends %s", ub);
    int h = gtype_new_simple(vm, GT_WILDCARD, tb);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_fd = nu;
    o->length = nu + nl;
    o->refs = malloc((size_t)(nu + nl > 0 ? nu + nl : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int i = 0; i < nu; i++) o->refs[i] = upper[i];
    for (int i = 0; i < nl; i++) o->refs[nu + i] = lower[i];
    return h;
}

static int gtype_new_var(Vm *vm, const char *name, int decl_h, const int *bounds, int nb) {
    int h = gtype_new_simple(vm, GT_VAR, name);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_fd = decl_h;
    o->length = nb;
    o->refs = malloc((size_t)(nb > 0 ? nb : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int i = 0; i < nb; i++) o->refs[i] = bounds[i];
    return h;
}

static int gtype_parse_type_sig(GSig *g);
static int gtype_parse_type_arg(GSig *g) {
    if (g->err || g->pos >= g->len) { g->err = 1; return -1; }
    char c = g->s[g->pos];
    if (c == '*') {
        g->pos++;
        int obj = intern_class_obj(g->vm, "java/lang/Object");
        return gtype_new_wildcard(g->vm, &obj, 1, NULL, 0);
    }
    if (c == '+') {
        g->pos++;
        int t = gtype_parse_type_sig(g);
        if (t < 0) return -1;
        return gtype_new_wildcard(g->vm, &t, 1, NULL, 0);
    }
    if (c == '-') {
        g->pos++;
        int t = gtype_parse_type_sig(g);
        if (t < 0) return -1;
        int obj = intern_class_obj(g->vm, "java/lang/Object");
        return gtype_new_wildcard(g->vm, &obj, 1, &t, 1);
    }
    return gtype_parse_type_sig(g);
}

static int gtype_parse_class_sig(GSig *g) {
    if (g->pos >= g->len || g->s[g->pos] != 'L') { g->err = 1; return -1; }
    g->pos++;
    char name[512]; size_t nl = 0;
    int args[64]; int na = 0;
    int owner = -1;
    for (;;) {
        while (g->pos < g->len) {
            char c = g->s[g->pos];
            if (c == '<' || c == '.' || c == ';') break;
            if (nl + 1 < sizeof(name)) name[nl++] = c;
            g->pos++;
        }
        name[nl] = 0;
        na = 0;
        if (g->pos < g->len && g->s[g->pos] == '<') {
            g->pos++;
            while (g->pos < g->len && g->s[g->pos] != '>' && na < 64) {
                int a = gtype_parse_type_arg(g);
                if (a < 0) { g->err = 1; return -1; }
                args[na++] = a;
            }
            if (g->pos < g->len && g->s[g->pos] == '>') g->pos++;
            else { g->err = 1; return -1; }
        }
        if (g->pos < g->len && g->s[g->pos] == '.') {
            g->pos++;
            int raw_outer = intern_class_obj(g->vm, name);
            if (raw_outer < 0) { g->err = 1; return -1; }
            if (na > 0) {
                owner = gtype_new_param(g->vm, raw_outer, owner, args, na);
            } else if (owner >= 0 && heap_get(g->vm, owner) && heap_get(g->vm, owner)->kind == OBJ_GTYPE) {
                owner = gtype_new_param(g->vm, raw_outer, owner, NULL, 0);
            } else {
                owner = -1;
            }
            if (nl + 1 < sizeof(name)) name[nl++] = '$';
            if (nl + 1 >= sizeof(name)) { g->err = 1; return -1; }
            continue;
        }
        if (g->pos < g->len && g->s[g->pos] == ';') g->pos++;
        break;
    }
    int raw = intern_class_obj(g->vm, name);
    if (raw < 0) { g->err = 1; return -1; }
    if (na > 0 || (owner >= 0 && heap_get(g->vm, owner) && heap_get(g->vm, owner)->kind == OBJ_GTYPE))
        return gtype_new_param(g->vm, raw, owner, args, na);
    return raw;
}

static int gtype_parse_var_sig(GSig *g) {
    g->pos++; /* T */
    char nm[256]; size_t nw = 0;
    while (g->pos < g->len && g->s[g->pos] != ';') {
        if (nw + 1 < sizeof(nm)) nm[nw++] = g->s[g->pos];
        g->pos++;
    }
    if (g->pos < g->len && g->s[g->pos] == ';') g->pos++;
    nm[nw] = 0;
    int obj = intern_class_obj(g->vm, "java/lang/Object");
    int bounds[8]; int nb = 1; bounds[0] = obj;
    return gtype_new_var(g->vm, nm, g->decl_h, bounds, nb);
}

static int gtype_parse_type_sig(GSig *g) {
    if (g->err || g->pos >= g->len) { g->err = 1; return -1; }
    char c = g->s[g->pos];
    if (c == 'L') return gtype_parse_class_sig(g);
    if (c == 'T') return gtype_parse_var_sig(g);
    if (c == '[') {
        g->pos++;
        int comp = gtype_parse_type_sig(g);
        if (comp < 0) return -1;
        Obj *co = heap_get(g->vm, comp);
        if (co && co->kind == OBJ_CLASS) {
            char cb[768], ab[800];
            gtype_class_text_to_typename(co->text, cb, sizeof(cb));
            /* Class 对象内部名使用 /；数组 Class 文本按描述符形式（[Ljava/lang/String; 或 [I） */
            const char *ct = co->text ? co->text : "java/lang/Object";
            if (ct[0] == '[') snprintf(ab, sizeof(ab), "[%s", ct);
            else if (strcmp(ct, "int") == 0) snprintf(ab, sizeof(ab), "[I");
            else if (strcmp(ct, "long") == 0) snprintf(ab, sizeof(ab), "[J");
            else if (strcmp(ct, "boolean") == 0) snprintf(ab, sizeof(ab), "[Z");
            else if (strcmp(ct, "byte") == 0) snprintf(ab, sizeof(ab), "[B");
            else if (strcmp(ct, "char") == 0) snprintf(ab, sizeof(ab), "[C");
            else if (strcmp(ct, "short") == 0) snprintf(ab, sizeof(ab), "[S");
            else if (strcmp(ct, "float") == 0) snprintf(ab, sizeof(ab), "[F");
            else if (strcmp(ct, "double") == 0) snprintf(ab, sizeof(ab), "[D");
            else snprintf(ab, sizeof(ab), "[L%s;", ct);
            return intern_class_obj(g->vm, ab);
        }
        return gtype_new_array(g->vm, comp);
    }
    if (c == 'B' || c == 'C' || c == 'D' || c == 'F' || c == 'I' || c == 'J' ||
        c == 'S' || c == 'Z' || c == 'V') {
        g->pos++;
        char one[2] = { c, 0 }, nm[16];
        desc_to_class_name(one, nm, sizeof(nm));
        return intern_class_obj(g->vm, nm);
    }
    g->err = 1;
    return -1;
}

static int gtype_skip_type_params(GSig *g) {
    if (g->pos < g->len && g->s[g->pos] == '<') {
        int depth = 0;
        while (g->pos < g->len) {
            char c = g->s[g->pos++];
            if (c == '<') depth++;
            else if (c == '>') { depth--; if (depth == 0) break; }
        }
    }
    return g->pos < g->len && g->s[g->pos] == '(' ? 0 : -1;
}

int gtype_make_type_array(Vm *vm, const int *hs, int n) {
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Type");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

int make_generic_param_types_array(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc) {
    if (owner_lc && mi >= 0 && mi < (int)owner_lc->cf.methods_count) {
        uint16_t si = owner_lc->cf.methods[mi].signature_index;
        const char *sig = si ? cf_utf8(&owner_lc->cf, si) : NULL;
        if (sig && sig[0]) {
            GSig g;
            g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
            if (sig[0] == '<' && gtype_skip_type_params(&g) != 0) g.err = 1;
            if (!g.err && g.pos < g.len && g.s[g.pos] == '(') {
                g.pos++;
                int hs[128]; int n = 0;
                while (g.pos < g.len && g.s[g.pos] != ')' && n < 128) {
                    int t = gtype_parse_type_sig(&g);
                    if (t < 0 || g.err) break;
                    hs[n++] = t;
                }
                if (!g.err && g.pos < g.len && g.s[g.pos] == ')') {
                    return gtype_make_type_array(vm, hs, n);
                }
            }
        }
    }
    return make_param_types_array(vm, desc);
}

int make_generic_param_type(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc, int idx) {
    if (idx >= 0) {
        int ah = make_generic_param_types_array(vm, owner_lc, mi, desc);
        Obj *ao = (ah >= 0) ? heap_get(vm, ah) : NULL;
        if (ao && ao->refs && idx < ao->length) {
            int th = ao->refs[idx];
            if (th >= 0 && heap_get(vm, th)) return th;
        }
    }
    char pd[256], cb[300]; cb[0] = 0;
    if (param_desc_at(desc, idx, pd, sizeof(pd)) == 0)
        desc_to_class_name(pd, cb, sizeof(cb));
    if (!cb[0]) strcpy(cb, "java/lang/Object");
    return intern_class_obj(vm, cb);
}

int make_generic_return_type(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc) {
    if (owner_lc && mi >= 0 && mi < (int)owner_lc->cf.methods_count) {
        uint16_t si = owner_lc->cf.methods[mi].signature_index;
        const char *sig = si ? cf_utf8(&owner_lc->cf, si) : NULL;
        if (sig && sig[0]) {
            GSig g;
            g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
            if (sig[0] == '<' && gtype_skip_type_params(&g) != 0) g.err = 1;
            if (!g.err && g.pos < g.len && g.s[g.pos] == '(') {
                g.pos++;
                int depth = 1;
                while (g.pos < g.len && depth > 0) {
                    char c = g.s[g.pos++];
                    if (c == '(') depth++;
                    else if (c == ')') depth--;
                }
                if (depth == 0) {
                    int t = gtype_parse_type_sig(&g);
                    if (t >= 0 && !g.err) return t;
                }
            }
        }
    }
    char cb[256]; cb[0] = 0;
    if (desc_return_to_class_name(desc, cb, sizeof(cb)) != 0 || !cb[0])
        snprintf(cb, sizeof(cb), "java/lang/Object");
    return intern_class_obj(vm, cb);
}

int make_generic_field_type(Vm *vm, const char *cls_name, int fi, const char *desc) {
    if (cls_name && fi >= 0 && vm && vm->loader) {
        LoadedClass *lc = cl_load(vm->loader, cls_name);
        if (lc && fi < (int)lc->cf.fields_count) {
            uint16_t si = lc->cf.fields[fi].signature_index;
            const char *sig = si ? cf_utf8(&lc->cf, si) : NULL;
            if (sig && sig[0]) {
                GSig g; g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
                int t = gtype_parse_type_sig(&g);
                if (t >= 0 && !g.err) return t;
            }
        }
    }
    char cb[256]; cb[0] = 0;
    if (desc_to_class_name(desc, cb, sizeof(cb)) != 0 || !cb[0])
        snprintf(cb, sizeof(cb), "java/lang/Object");
    return intern_class_obj(vm, cb);
}

static int gtype_skip_class_header(GSig *g) {
    if (g->pos < g->len && g->s[g->pos] == '<') {
        int depth = 0;
        while (g->pos < g->len) {
            char c = g->s[g->pos++];
            if (c == '<') depth++;
            else if (c == '>') { depth--; if (depth == 0) break; }
        }
        if (depth != 0) g->err = 1;
    }
    return g->err ? -1 : 0;
}

int make_generic_superclass(Vm *vm, LoadedClass *self) {
    if (!vm || !self) return -1;
    if (self->cf.access_flags & ACC_INTERFACE) return -1;
    const char *sig = self->cf.signature_index ? cf_utf8(&self->cf, self->cf.signature_index) : NULL;
    if (sig && sig[0]) {
        GSig g; g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
        if (gtype_skip_class_header(&g) == 0) {
            int t = gtype_parse_type_sig(&g);
            if (t >= 0 && !g.err) return t;
        }
    }
    LoadedClass *sup = ensure_super(vm, self);
    if (sup && sup->name) return intern_class_obj(vm, sup->name);
    return -1;
}

int make_generic_interfaces_array(Vm *vm, LoadedClass *self) {
    if (!vm || !self) return -1;
    int hs[64]; int n = 0;
    int parsed = 0;
    const char *sig = self->cf.signature_index ? cf_utf8(&self->cf, self->cf.signature_index) : NULL;
    if (sig && sig[0]) {
        GSig g; g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
        if (gtype_skip_class_header(&g) == 0) {
            /* 类签名首项是直接超类，随后是直接接口 */
            int sup = gtype_parse_type_sig(&g);
            if (sup >= 0 && !g.err) {
                parsed = 1;
                while (g.pos < g.len && !g.err && n < 64) {
                    int t = gtype_parse_type_sig(&g);
                    if (t < 0 || g.err) { parsed = 0; break; }
                    hs[n++] = t;
                }
            }
        }
    }
    if (!parsed) {
        n = 0;
        for (uint16_t i = 0; i < self->cf.interfaces_count && n < 64; i++) {
            const char *iname = cp_class_utf8(&self->cf, self->cf.interfaces[i]);
            int ih = iname ? intern_class_obj(vm, iname) : -1;
            if (ih >= 0) hs[n++] = ih;
        }
    }
    return gtype_make_type_array(vm, hs, n);
}

static int gtype_get_class_handle(Vm *vm, Obj *o) {
    if (!vm || !o || o->kind != OBJ_GTYPE) return -1;
    switch (o->native_aux) {
        case GT_PARAM: return intern_class_obj(vm, "java/lang/reflect/ParameterizedType");
        case GT_ARRAY: return intern_class_obj(vm, "java/lang/reflect/GenericArrayType");
        case GT_WILDCARD: return intern_class_obj(vm, "java/lang/reflect/WildcardType");
        case GT_VAR: return intern_class_obj(vm, "java/lang/reflect/TypeVariable");
        default: return intern_class_obj(vm, "java/lang/reflect/Type");
    }
}

/* 处理 OBJ_GTYPE 上的反射方法调用；返回 1=已处理，0=未处理，-1=错误。 */
int gtype_invoke(Vm *vm, Frame *f, Obj *o, const char *owner, const char *name,
                        const char *desc, int argc) {
    if (!o || o->kind != OBJ_GTYPE) return 0;
    (void)owner;
    int base = f->sp - argc - 1;
    if (base < 0) return -1;
    if (strcmp(name, "toString") == 0 || strcmp(name, "getTypeName") == 0) {
        if (argc != 0) return -1;
        const char *t = o->text ? o->text : "?";
        int sh = string_alloc(vm, t, strlen(t));
        if (sh < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(sh);
        return 1;
    }
    if (strcmp(name, "hashCode") == 0) {
        if (argc != 0) return -1;
        unsigned h = 5381u;
        for (const char *p = o->text ? o->text : ""; *p; p++) h = h * 33u + (unsigned char)*p;
        h ^= (unsigned)o->native_aux * 2654435761u;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int((int)(h & 0x7fffffff));
        return 1;
    }
    if (strcmp(name, "equals") == 0) {
        if (argc != 1) return -1;
        Value av = f->stack[base + 1];
        int eq = 0;
        if (av.kind == VAL_REF) {
            Obj *oth = heap_get(vm, av.data);
            if (oth == o) eq = 1;
            else if (oth && oth->kind == OBJ_GTYPE && oth->native_aux == o->native_aux &&
                     o->text && oth->text && strcmp(o->text, oth->text) == 0) eq = 1;
        }
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(eq);
        return 1;
    }
    if (strcmp(name, "getClass") == 0 && argc == 0) {
        int ch = gtype_get_class_handle(vm, o);
        if (ch < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ch);
        return 1;
    }
    if (o->native_aux == GT_PARAM && strcmp(name, "getRawType") == 0 && argc == 0) {
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = o->native_fd >= 0 ? v_ref(o->native_fd) : v_null();
        return 1;
    }
    if (o->native_aux == GT_PARAM && strcmp(name, "getOwnerType") == 0 && argc == 0) {
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = o->native_handle >= 0 ? v_ref((int)o->native_handle) : v_null();
        return 1;
    }
    if (o->native_aux == GT_PARAM && strcmp(name, "getActualTypeArguments") == 0 && argc == 0) {
        int ah = gtype_make_type_array(vm, o->refs, o->length);
        if (ah < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (o->native_aux == GT_ARRAY && strcmp(name, "getGenericComponentType") == 0 && argc == 0) {
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        int ch = (o->refs && o->length > 0) ? o->refs[0] : -1;
        f->stack[f->sp++] = ch >= 0 ? v_ref(ch) : v_null();
        return 1;
    }
    if (o->native_aux == GT_WILDCARD && strcmp(name, "getUpperBounds") == 0 && argc == 0) {
        int nu = o->native_fd > 0 ? o->native_fd : 0;
        int ah = gtype_make_type_array(vm, o->refs, nu);
        if (ah < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (o->native_aux == GT_WILDCARD && strcmp(name, "getLowerBounds") == 0 && argc == 0) {
        int nu = o->native_fd > 0 ? o->native_fd : 0;
        int nl = o->length - nu;
        int ah = gtype_make_type_array(vm, o->refs ? o->refs + nu : NULL, nl);
        if (ah < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (o->native_aux == GT_VAR) {
        if (strcmp(name, "getName") == 0 && argc == 0) {
            const char *t = o->text ? o->text : "";
            int sh = string_alloc(vm, t, strlen(t));
            if (sh < 0) return -1;
            f->sp = base;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(sh);
            return 1;
        }
        if (strcmp(name, "getBounds") == 0 && argc == 0) {
            int ah = gtype_make_type_array(vm, o->refs, o->length);
            if (ah < 0) return -1;
            f->sp = base;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(ah);
            return 1;
        }
        if (strcmp(name, "getGenericDeclaration") == 0 && argc == 0) {
            f->sp = base;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = o->native_fd >= 0 ? v_ref((int)o->native_fd) : v_null();
            return 1;
        }
    }
    if ((strcmp(name, "getAnnotatedBounds") == 0 || strcmp(name, "getAnnotatedActualTypeArguments") == 0) && argc == 0) {
        int ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = heap_at(vm, ah);
        ao->length = 0;
        ao->elem_kind = OBJ_INSTANCE;
        ao->elem_cls = vm_dup_str("java/lang/reflect/AnnotatedType");
        ao->refs = malloc(sizeof(int32_t));
        if (!ao->refs) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (getenv("CSG_DEBUG_GTYPE"))
        fprintf(stderr, "[gtype-unknown] %s.%s%s aux=%d text=%s\n", owner ? owner : "?", name, desc, o->native_aux, o->text ? o->text : "?");
    /* 未实现的方法：弹栈并按返回类型压默认值，避免破坏调用方栈 */
    const char *rp = desc ? strchr(desc, ')') : NULL;
    char rt = (rp && rp[1]) ? rp[1] : 'V';
    f->sp = base;
    if (rt == 'V') return 1;
    if (rt == 'J') return push_long(f, 0) == 0 ? 1 : -1;
    if (rt == 'D') return push_double(f, 0.0) == 0 ? 1 : -1;
    if (f->sp >= f->stack_cap) return -1;
    if (rt == 'F') f->stack[f->sp++] = v_float(0.0f);
    else if (rt == 'Z' || rt == 'B' || rt == 'C' || rt == 'S' || rt == 'I') f->stack[f->sp++] = v_int(0);
    else f->stack[f->sp++] = v_null();
    return 1;
}

typedef struct {
    uint8_t state; /* 0=未解析 1=无注解默认值 2=有默认值 */
    AnnVal val;
} ClassReflDef;

typedef struct {
    Vm *vm_owner;
    int class_ann_h;
    int decl_methods_h;
    int pub_methods_h;
    int methods_cap;
    int fields_cap;
    int midx_nb;          /* 方法名哈希桶数（0=索引不可用） */
    uint32_t midx_off;    /* 方法名索引数组相对本结构体的字节偏移 */
    ClassReflDef *mdefs; /* 每个方法的注解默认值缓存（避免高频重复解析字节码属性） */
} ClassReflCache;

static uint32_t refl_name_hash(const char *s) {
    uint32_t h = 2166136261u;
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint32_t)*p;
        h *= 16777619u;
    }
    return h;
}

/* 取类的方法名哈希索引：next[methods] + buckets[midx_nb]，节点存方法下标，
   桶链表按 name hash 分桶，find_method_in_single_lc 只遍历同名哈希候选。 */
static int refl_midx_arrays(ClassReflCache *rc, int **next, int **buckets, int *nb) {
    if (!rc || rc->midx_nb <= 0) return 0;
    int32_t *base = (int32_t *)((uint8_t *)rc + rc->midx_off);
    if (next) *next = base;
    if (buckets) *buckets = base + rc->methods_cap;
    if (nb) *nb = rc->midx_nb;
    return 1;
}

static Vm *g_refl_empty_vm = NULL;
static int g_empty_ann_arr_h = -1;
static int g_empty_cls_arr_h = -1;
static int g_empty_meth_arr_h = -1;

static void refl_ensure_empty_vm(Vm *vm) {
    if (g_refl_empty_vm != vm) {
        g_refl_empty_vm = vm;
        g_empty_ann_arr_h = -1;
        g_empty_cls_arr_h = -1;
        g_empty_meth_arr_h = -1;
    }
}

static ClassReflCache *refl_cache_get(Vm *vm, LoadedClass *lc,
                                      int **out_mobjs, int **out_manns,
                                      int **out_fanns) {
    if (!vm || !lc) return NULL;
    int mcap = (int)lc->cf.methods_count;
    int fcap = (int)lc->cf.fields_count;
    ClassReflCache *rc = (ClassReflCache *)lc->refl_cache;
    if (!rc || rc->methods_cap != mcap || rc->fields_cap != fcap) {
        free(rc);
        size_t int_bytes = (((size_t)mcap * 2u + (size_t)fcap) * sizeof(int) + 7u) & ~(size_t)7u;
        size_t midx_off = (sizeof(ClassReflCache) + int_bytes +
                           (size_t)mcap * sizeof(ClassReflDef) + 7u) & ~(size_t)7u;
        int nb = 16;
        while (nb < mcap * 2 && nb < 1024) nb <<= 1;
        size_t sz = midx_off + ((size_t)mcap + (size_t)nb) * sizeof(int32_t);
        rc = (ClassReflCache *)malloc(sz);
        if (!rc) { lc->refl_cache = NULL; return NULL; }
        rc->vm_owner = NULL;
        rc->methods_cap = mcap;
        rc->fields_cap = fcap;
        rc->midx_nb = nb;
        rc->midx_off = (uint32_t)midx_off;
        rc->mdefs = (ClassReflDef *)((uint8_t *)(rc + 1) + int_bytes);
        int *midx_next = NULL, *midx_buckets = NULL;
        refl_midx_arrays(rc, &midx_next, &midx_buckets, NULL);
        for (int i = 0; i < mcap; i++) midx_next[i] = -1;
        for (int b = 0; b < nb; b++) midx_buckets[b] = -1;
        for (int i = 0; i < mcap; i++) {
            const char *mn = cf_utf8(&lc->cf, lc->cf.methods[i].name_index);
            if (!mn) continue;
            int b = (int)(refl_name_hash(mn) & (uint32_t)(nb - 1));
            midx_next[i] = midx_buckets[b];
            midx_buckets[b] = i;
        }
        lc->refl_cache = rc;
    }
    int *mobjs = (int *)(rc + 1);
    int *manns = mobjs + mcap;
    int *fanns = manns + mcap;
    if (rc->vm_owner != vm) {
        rc->vm_owner = vm;
        rc->class_ann_h = -1;
        rc->decl_methods_h = -1;
        rc->pub_methods_h = -1;
        for (int i = 0; i < mcap; i++) {
            mobjs[i] = -1;
            manns[i] = -1;
            rc->mdefs[i].state = 0;
        }
        for (int i = 0; i < fcap; i++) {
            fanns[i] = -1;
        }
    }
    if (out_mobjs) *out_mobjs = mobjs;
    if (out_manns) *out_manns = manns;
    if (out_fanns) *out_fanns = fanns;
    return rc;
}

static int shallow_clone_ref_array(Vm *vm, int proto_h) {
    Obj *src = (proto_h >= 0) ? heap_get(vm, proto_h) : NULL;
    if (!src) return -1;
    int32_t n = src->length;
    if (n == 0) return proto_h;
    uint8_t k = src->kind;
    uint8_t ek = src->elem_kind;
    int ah = heap_alloc(vm, (ObjKind)k);
    if (ah < 0) return -1;
    src = heap_get(vm, proto_h);
    Obj *dst = heap_at(vm, ah);
    dst->length = n;
    dst->elem_kind = ek;
    /* 反射数组的 elem_cls 为只读共享字符串、refs 从 VM arena 分配：
       避免每次 getDeclaredMethods()/getAnnotations() 克隆都 malloc+free 两块堆内存，
       显著降低 AOP 注解扫描阶段的高频元数据克隆开销（heap_release 会按标志位跳过）。 */
    dst->elem_cls = src->elem_cls;
    dst->text_owned |= OBJ_FLAG_ELEM_ARENA;
    int32_t *refs = (int32_t *)vm_arena_alloc(vm, (size_t)n * sizeof(int32_t));
    if (!refs) return -1;
    dst->refs = refs;
    dst->text_owned |= OBJ_FLAG_DATA_ARENA;
    memcpy(dst->refs, src->refs, (size_t)n * sizeof(int32_t));
    return ah;
}

int refl_shallow_clone_array(Vm *vm, int proto_h) {
    return shallow_clone_ref_array(vm, proto_h);
}

int make_param_types_array(Vm *vm, const char *desc) {
    if (desc && desc[0] == '(' && desc[1] == ')') {
        refl_ensure_empty_vm(vm);
        if (g_empty_cls_arr_h >= 0) return g_empty_cls_arr_h;
        int ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = heap_at(vm, ah);
        ao->length = 0;
        ao->elem_kind = OBJ_CLASS;
        ao->elem_cls = vm_dup_str("java/lang/Class");
        ao->refs = malloc(sizeof(int32_t));
        if (!ao->refs) return -1;
        g_empty_cls_arr_h = ah;
        return ah;
    }
    int hs[64]; int n = 0;
    const char *p = desc ? desc + 1 : NULL;
    while (p && *p && *p != ')' && n < 64) {
        const char *start = p;
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        size_t len = (size_t)(p - start);
        char tmp[256], cb[300];
        if (len >= sizeof(tmp)) return -1;
        memcpy(tmp, start, len); tmp[len] = 0;
        if (desc_to_class_name(tmp, cb, sizeof(cb)) != 0) continue;
        int ch = intern_class_obj(vm, cb);
        if (ch < 0) return -1;
        hs[n++] = ch;
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_CLASS;
    ao->elem_cls = vm_dup_str("java/lang/Class");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

typedef struct { const uint8_t *d; size_t len; size_t pos; int err; } AnnRd;
static uint16_t ard_u2(AnnRd *r) {
    if (r->err || r->pos + 2 > r->len) { r->err = 1; return 0; }
    uint16_t v = (uint16_t)((r->d[r->pos] << 8) | r->d[r->pos + 1]); r->pos += 2; return v;
}
static uint32_t ard_u4(AnnRd *r) {
    if (r->err || r->pos + 4 > r->len) { r->err = 1; return 0; }
    uint32_t v = ((uint32_t)r->d[r->pos] << 24) | ((uint32_t)r->d[r->pos + 1] << 16) |
                 ((uint32_t)r->d[r->pos + 2] << 8) | r->d[r->pos + 3]; r->pos += 4; return v;
}
static uint8_t ard_u1(AnnRd *r) {
    if (r->err || r->pos + 1 > r->len) { r->err = 1; return 0; }
    return r->d[r->pos++];
}
static void ard_skip(AnnRd *r, size_t n) {
    if (r->err || r->pos + n > r->len) { r->err = 1; return; }
    r->pos += n;
}
static void ard_skip_attrs(AnnRd *r) {
    uint16_t n = ard_u2(r);
    for (int i = 0; i < n && !r->err; i++) {
        ard_u2(r); uint32_t len = ard_u4(r); ard_skip(r, len);
    }
}
static void ard_skip_elem(AnnRd *r) {
    uint8_t tag = ard_u1(r);
    switch (tag) {
        case 'B': case 'C': case 'D': case 'F': case 'I': case 'J': case 'S': case 'Z': case 's': case 'c':
            ard_u2(r); break;
        case 'e': ard_u2(r); ard_u2(r); break;
        case '@': {
            ard_u2(r); uint16_t np = ard_u2(r);
            for (int i = 0; i < np && !r->err; i++) { ard_u2(r); ard_skip_elem(r); }
            break;
        }
        case '[': {
            uint16_t n = ard_u2(r);
            for (int i = 0; i < n && !r->err; i++) ard_skip_elem(r);
            break;
        }
        default: r->err = 1; break;
    }
}
static int ard_find_attrs(LoadedClass *lc, int is_method, int mi, size_t *attr_start, int *attr_count) {
    if (!lc || !lc->bytes || lc->bytes_len < 10) return -1;
    AnnRd r = { lc->bytes, lc->bytes_len, 8, 0 };
    uint16_t cp_count = ard_u2(&r);
    for (uint16_t i = 1; i < cp_count && !r.err; i++) {
        uint8_t tag = ard_u1(&r);
        switch (tag) {
            case 1: { uint16_t n = ard_u2(&r); ard_skip(&r, n); break; }
            case 3: case 4: case 9: case 10: case 11: case 12: case 17: case 18: ard_skip(&r, 4); break;
            case 5: case 6: ard_skip(&r, 8); i++; break;
            case 7: case 8: case 16: case 19: case 20: ard_skip(&r, 2); break;
            case 15: ard_skip(&r, 3); break;
            default: return -1;
        }
    }
    ard_skip(&r, 6); /* access, this, super */
    uint16_t ic = ard_u2(&r); ard_skip(&r, (size_t)ic * 2);
    uint16_t fc = ard_u2(&r);
    if (is_method == 2) {
        /* 字段属性（RuntimeVisibleAnnotations）：先跳过 fields 之前的 interfaces 已跳过，此处遍历 field_info */
        for (uint16_t i = 0; i < fc && !r.err; i++) {
            ard_skip(&r, 6);
            if ((int)i == mi) {
                size_t p = r.pos; uint16_t ac = ard_u2(&r);
                if (r.err) return -1;
                *attr_start = p; *attr_count = ac; return 0;
            }
            ard_skip_attrs(&r);
        }
        return -1;
    }
    for (uint16_t i = 0; i < fc && !r.err; i++) { ard_skip(&r, 6); ard_skip_attrs(&r); }
    uint16_t mc = ard_u2(&r);
    if (!is_method) {
        for (uint16_t i = 0; i < mc && !r.err; i++) { ard_skip(&r, 6); ard_skip_attrs(&r); }
        size_t cp0 = r.pos;
        uint16_t ac = ard_u2(&r);
        if (r.err) return -1;
        *attr_start = cp0; *attr_count = ac; return 0;
    }
    for (uint16_t i = 0; i < mc && !r.err; i++) {
        ard_skip(&r, 6);
        if ((int)i == mi) {
            size_t p = r.pos; uint16_t ac = ard_u2(&r);
            if (r.err) return -1;
            *attr_start = p; *attr_count = ac; return 0;
        }
        ard_skip_attrs(&r);
    }
    return -1;
}

int static_ref_field_value(Vm *vm, const char *cls, const char *fld);
static int parse_ann_elem(Vm *vm, LoadedClass *lc, AnnRd *r, AnnVal *out);
static int cp_utf8_safe(LoadedClass *lc, uint16_t i) { (void)lc; (void)i; return 0; }
static int ard_cp_int(LoadedClass *lc, uint16_t i, int32_t *out) {
    if (!lc || !lc->cf.cp || i == 0 || i >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[i];
    if (e->tag == 3) { *out = (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo); return 0; }
    return -1;
}
static int ard_cp_long(LoadedClass *lc, uint16_t i, int64_t *out) {
    if (!lc || !lc->cf.cp || i == 0 || i >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[i];
    if (e->tag == 5) { uint64_t v = ((uint64_t)e->u.lval.hi << 32) | e->u.lval.lo; *out = (int64_t)v; return 0; }
    return -1;
}
static int ard_cp_string(LoadedClass *lc, uint16_t idx, char *buf, size_t cap) {
    if (!lc || !lc->cf.cp || idx == 0 || idx >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[idx];
    const char *u = NULL;
    if (e->tag == 8) u = cf_utf8(&lc->cf, e->u.class_ref.name_index);
    else if (e->tag == 1) u = cf_utf8(&lc->cf, idx);
    if (!u || strlen(u) >= cap) return -1;
    strcpy(buf, u); return 0;
}
static int ard_cp_class_desc(LoadedClass *lc, uint16_t idx, char *buf, size_t cap) {
    if (!lc || !lc->cf.cp || idx == 0 || idx >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[idx];
    const char *u = NULL;
    if (e->tag == 7) u = cf_utf8(&lc->cf, e->u.class_ref.name_index);
    else if (e->tag == 1) u = cf_utf8(&lc->cf, idx);
    if (!u || strlen(u) >= cap) return -1;
    strcpy(buf, u); return 0;
}
static int build_ann_obj(Vm *vm, LoadedClass *lc, AnnRd *ar, uint16_t ti, int *out_h) {
    uint16_t np = ard_u2(ar);
    if (ar->err) return -1;
    const char *td = cf_utf8(&lc->cf, ti);
    if (!td) return -1;
    size_t tl = strlen(td);
    if (tl >= 2 && td[0] == 'L' && td[tl-1] == ';') { td++; tl -= 2; }
    char nb[256];
    if (tl >= sizeof(nb)) return -1;
    memcpy(nb, td, tl); nb[tl] = 0;
    int ah = heap_alloc(vm, OBJ_ANNOTATION);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->elem_cls = vm_dup_str(nb);
    ao->text = ao->elem_cls;
    ObjAnno *an = NULL;
    if (np > 0) {
        an = calloc(1, sizeof(*an));
        if (an) {
            an->keys = calloc((size_t)np, sizeof(char *));
            an->tags = calloc((size_t)np, sizeof(uint8_t));
            an->refs = calloc((size_t)np, sizeof(int32_t));
            an->ints = calloc((size_t)np, sizeof(int64_t));
            an->dbls = calloc((size_t)np, sizeof(double));
        }
        ao->anno = an;
    }
    for (int k = 0; k < np && !ar->err; k++) {
        uint16_t ni = ard_u2(ar);
        const char *nm = cf_utf8(&lc->cf, ni);
        AnnVal av; memset(&av, 0, sizeof(av)); av.ref = -1;
        if (parse_ann_elem(vm, lc, ar, &av) != 0) return -1;
        if (!nm || !an || !an->keys) continue;
        int i = an->n++;
        an->keys[i] = vm_dup_str(nm);
        if (getenv("CSG_DEBUG_ANN") && strstr(nb, "annotation/Import") != NULL) fprintf(stderr, "[ann-attr] %s.%s tag=%c ref=%d\n", nb, nm, av.tag, av.ref);
        an->tags[i] = av.tag;
        an->refs[i] = av.ref;
        an->ints[i] = av.iv;
        an->dbls[i] = av.dv;
    }
    if (ar->err) return -1;
    *out_h = ah; return 0;
}
static int parse_ann_elem(Vm *vm, LoadedClass *lc, AnnRd *r, AnnVal *out) {
    uint8_t tag = ard_u1(r);
    memset(out, 0, sizeof(*out)); out->ref = -1; out->tag = tag;
    switch (tag) {
    case 'B': case 'C': case 'I': case 'S': case 'Z': {
        uint16_t ci = ard_u2(r); int32_t v = 0;
        if (ard_cp_int(lc, ci, &v) != 0) return -1;
        out->iv = v; return 0;
    }
    case 'J': { uint16_t ci = ard_u2(r); int64_t v = 0; if (ard_cp_long(lc, ci, &v) != 0) return -1; out->iv = v; return 0; }
    case 'F': case 'D': {
        uint16_t ci = ard_u2(r);
        if (!lc || !lc->cf.cp || ci == 0 || ci >= lc->cf.cp_count) return -1;
        CpEntry *e = &lc->cf.cp[ci];
        if (tag == 'F' && e->tag == 4) { uint32_t bits = ((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo; float fv; memcpy(&fv, &bits, 4); out->dv = fv; return 0; }
        if (tag == 'D' && e->tag == 6) { uint64_t bits = ((uint64_t)e->u.lval.hi << 32) | e->u.lval.lo; double dv; memcpy(&dv, &bits, 8); out->dv = dv; return 0; }
        return -1;
    }
    case 's': {
        uint16_t si = ard_u2(r); char buf[1024];
        if (ard_cp_string(lc, si, buf, sizeof(buf)) != 0) return -1;
        int h = string_alloc(vm, buf, strlen(buf)); if (h < 0) return -1;
        out->ref = h; return 0;
    }
    case 'c': {
        uint16_t ci = ard_u2(r); char desc[512], cb[600];
        if (ard_cp_class_desc(lc, ci, desc, sizeof(desc)) != 0) return -1;
        if (desc_to_class_name(desc, cb, sizeof(cb)) != 0) return -1;
        int h = intern_class_obj(vm, cb); if (h < 0) return -1;
        out->ref = h; return 0;
    }
    case 'e': {
        uint16_t ti = ard_u2(r), ni = ard_u2(r);
        char desc[512], cls[600], nm[256];
        if (ard_cp_class_desc(lc, ti, desc, sizeof(desc)) != 0) return -1;
        if (desc_to_class_name(desc, cls, sizeof(cls)) != 0) return -1;
        const char *cn = cf_utf8(&lc->cf, ni);
        if (!cn || strlen(cn) >= sizeof(nm)) return -1;
        strcpy(nm, cn);
        int h = static_ref_field_value(vm, cls, nm); if (h < 0) return -1;
        out->ref = h; return 0;
    }
    case '@': {
        uint16_t ti = ard_u2(r); int h = -1;
        if (build_ann_obj(vm, lc, r, ti, &h) != 0) return -1;
        out->ref = h; return 0;
    }
    case '[': {
        uint16_t n = ard_u2(r);
        int *refs = n ? malloc((size_t)n * sizeof(int)) : NULL;
        int64_t *ints = n ? malloc((size_t)n * sizeof(int64_t)) : NULL;
        double *dbls = n ? malloc((size_t)n * sizeof(double)) : NULL;
        uint8_t et = 0; int all_int = 1, all_str = 1, all_cls = 1, all_ann = 1;
        for (int i = 0; i < n && !r->err; i++) {
            AnnVal av; if (parse_ann_elem(vm, lc, r, &av) != 0) return -1;
            if (i == 0) et = av.tag;
            if (refs) refs[i] = av.ref;
            if (ints) ints[i] = av.iv;
            if (dbls) dbls[i] = av.dv;
            if (!(av.tag=='B'||av.tag=='C'||av.tag=='I'||av.tag=='S'||av.tag=='Z'||av.tag=='J')) all_int = 0;
            if (av.tag != 's') all_str = 0;
            if (!(av.tag == 'c')) all_cls = 0;
            if (av.tag != '@') all_ann = 0;
        }
        if (r->err) return -1;
        if (getenv("CSG_DEBUG_ANN")) {
            fprintf(stderr, "[arr] n=%d all_int=%d all_str=%d all_cls=%d", n, all_int, all_str, all_cls);
            for (int ii = 0; ii < n && ii < 4; ii++) {
                Obj *eo = refs[ii] >= 0 ? heap_get(vm, refs[ii]) : NULL;
                fprintf(stderr, " [%d]kind=%d text=%s", ii, eo?(int)eo->kind:-1, (eo && eo->text)?eo->text:"?");
            }
            fprintf(stderr, "\n");
        }
        int ah = -1;
        if (n > 0 && all_int) {
            ah = heap_alloc(vm, OBJ_INT_ARRAY); if (ah < 0) return -1;
            Obj *ao = heap_at(vm, ah); ao->length = n;
            ao->ints = malloc((size_t)n * sizeof(int32_t));
            for (int i = 0; i < n; i++) ao->ints[i] = (int32_t)ints[i];
        } else if (n == 0 || all_str) {
            ah = heap_alloc(vm, OBJ_STRING_ARRAY); if (ah < 0) return -1;
            Obj *ao = heap_at(vm, ah); ao->length = n;
            ao->elem_kind = OBJ_STRING; ao->elem_cls = vm_dup_str("java/lang/String");
            ao->refs = malloc((size_t)(n?n:1) * sizeof(int32_t));
            for (int i = 0; i < n; i++) ao->refs[i] = refs[i];
        } else {
            ah = heap_alloc(vm, OBJ_REF_ARRAY); if (ah < 0) return -1;
            Obj *ao = heap_at(vm, ah); ao->length = n;
            if (all_cls) { ao->elem_kind = OBJ_CLASS; ao->elem_cls = vm_dup_str("java/lang/Class"); }
            else if (all_ann) { ao->elem_kind = OBJ_ANNOTATION; ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation"); }
            else {
                /* J4-C：注解数组成员若是同一枚举类的枚举常量，应按该枚举类建数组（而非 Object[]），
                   否则 Spring TypeMappedAnnotation 对 RequestMethod[] 等属性做 isInstance 会失败。 */
                const char *common_enum = NULL;
                int same_enum = (n > 0);
                for (int i = 0; i < n && same_enum; i++) {
                    Obj *eo = refs[i] >= 0 ? heap_get(vm, refs[i]) : NULL;
                    if (!eo || eo->kind != OBJ_INSTANCE || !eo->inst_class || !eo->inst_class->name ||
                        !(eo->inst_class->cf.access_flags & ACC_ENUM)) { same_enum = 0; break; }
                    if (!common_enum) common_enum = eo->inst_class->name;
                    else if (strcmp(common_enum, eo->inst_class->name) != 0) { same_enum = 0; break; }
                }
                ao->elem_kind = OBJ_INSTANCE;
                if (same_enum && common_enum) ao->elem_cls = vm_dup_str(common_enum);
                else ao->elem_cls = vm_dup_str("java/lang/Object");
            }
            ao->refs = malloc((size_t)(n?n:1) * sizeof(int32_t));
            for (int i = 0; i < n; i++) ao->refs[i] = refs[i];
        }
        free(refs); free(ints); free(dbls);
        out->ref = ah; return 0;
    }
    default:
        return -1;
    }
}
static int ann_attr_find(Obj *ao, const char *name) {
    if (!ao || ao->kind != OBJ_ANNOTATION || !name || !ao->anno || !ao->anno->keys) return -1;
    ObjAnno *an = ao->anno;
    for (int i = 0; i < an->n; i++)
        if (an->keys[i] && strcmp(an->keys[i], name) == 0) return i;
    return -1;
}
int push_ann_val(Vm *vm, Frame *f, AnnVal *av, const char *rp) {
    (void)vm;
    if (!rp || !rp[0]) rp = "V";
    switch (*rp) {
    case 'Z': case 'B': case 'C': case 'S': case 'I':
        if (f->sp >= f->stack_cap) return -1; f->stack[f->sp++] = v_int((int32_t)av->iv); return 0;
    case 'J': return push_long(f, av->iv);
    case 'D': return push_double(f, av->dv);
    case 'F': { float fv = (float)av->dv; if (f->sp >= f->stack_cap) return -1; f->stack[f->sp++] = v_float(fv); return 0; }
    case 'L': case '[':
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = av->ref >= 0 ? v_ref(av->ref) : v_null();
        return 0;
    default:
        if (f->sp >= f->stack_cap) return -1; f->stack[f->sp++] = v_null(); return 0;
    }
}
static int push_annotation_attr_value(Vm *vm, Frame *f, Obj *ao, const char *mname, const char *rp) {
    int ai = ann_attr_find(ao, mname);
    if (ai < 0) return 1;
    AnnVal av; memset(&av, 0, sizeof(av)); av.tag = ao->anno->tags[ai];
    av.ref = ao->anno->refs[ai]; av.iv = ao->anno->ints[ai]; av.dv = ao->anno->dbls[ai];
    return push_ann_val(vm, f, &av, rp) == 0 ? 0 : -1;
}
int load_method_annotation_default(Vm *vm, LoadedClass *lc, int mi, AnnVal *out) {
    if (!lc || !lc->bytes || mi < 0) return 1;
    /* 注解成员默认值在 AOP/注解元数据扫描时会被反复读取（每次都要遍历方法属性表并解析
       AnnotationDefault）；按 (类, 方法下标) 缓存解析结果。 */
    ClassReflDef *def = NULL;
    {
        ClassReflCache *rc = refl_cache_get(vm, lc, NULL, NULL, NULL);
        if (rc && rc->mdefs && mi < rc->methods_cap) {
            def = &rc->mdefs[mi];
            if (def->state == 1) return 1;
            if (def->state == 2) { *out = def->val; return 0; }
        }
    }
    size_t apos = 0; int ac = 0;
    if (ard_find_attrs(lc, 1, mi, &apos, &ac) != 0) return 1;
    AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
    for (int ai = 0; ai < ac && !r.err; ai++) {
        uint16_t an = ard_u2(&r); uint32_t alen = ard_u4(&r);
        size_t end = r.pos + alen;
        const char *aname = cf_utf8(&lc->cf, an);
        if (aname && strcmp(aname, "AnnotationDefault") == 0 && end <= r.len) {
            AnnRd ar = { lc->bytes, end, r.pos, 0 };
            AnnVal av; memset(&av, 0, sizeof(av)); av.ref = -1;
            if (parse_ann_elem(vm, lc, &ar, &av) != 0) return -1;
            *out = av;
            if (def) { def->state = 2; def->val = av; }
            return 0;
        }
        r.pos = end;
    }
    if (def) def->state = 1;
    return 1;
}
int box_primitive_value(Vm *vm, char t, int64_t iv, double dv) {
    const char *wn = primitive_wrapper_internal(t);
    if (!wn || !vm->loader) return -1;
    LoadedClass *wl = cl_load(vm->loader, wn);
    if (!wl) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = wl;
    if (init_instance_slots(vm, o, wl) != 0) return -1;
    int fi = find_field_index(&wl->cf, "value");
    if (fi >= 0) {
        int si = instance_base(vm, wl) + instance_slot_index(&wl->cf, fi);
        if (si >= 0 && si < o->slot_count) {
            if (t == 'J') { o->slots[si].kind = VAL_LONG; o->slots[si].ldata = iv; }
            else if (t == 'D') { o->slots[si].kind = VAL_DOUBLE; o->slots[si].ddata = dv; }
            else if (t == 'F') { o->slots[si].kind = VAL_FLOAT; o->slots[si].fdata = (float)dv; }
            else { o->slots[si].kind = VAL_INT; o->slots[si].data = (int32_t)iv; }
        }
    }
    return h;
}
static int push_ann_val_ctx(Vm *vm, Frame *f, AnnVal *av, const char *rp, int boxed) {
    if (boxed && rp && strchr("ZBCSIJFD", rp[0])) {
        int h = box_primitive_value(vm, rp[0], av->iv, av->dv);
        if (h < 0) return -1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(h);
        return 0;
    }
    return push_ann_val(vm, f, av, rp);
}
/* returns 1 if no attr/default; 0 pushed; -1 error */
int push_annotation_result(Vm *vm, Frame *f, Obj *ao, const char *mname,
                                  const char *rp, LoadedClass *dlc, int mi, int boxed) {
    AnnVal av; int have = 0;
    int ai = ann_attr_find(ao, mname);
    if (ai >= 0) {
        memset(&av, 0, sizeof(av)); av.tag = ao->anno->tags[ai];
        av.ref = ao->anno->refs[ai]; av.iv = ao->anno->ints[ai]; av.dv = ao->anno->dbls[ai];
        have = 1;
    } else if (dlc && mi >= 0) {
        int lr = load_method_annotation_default(vm, dlc, mi, &av);
        if (lr < 0) return -1;
        if (lr == 0) have = 1;
    }
    if (!have) return 1;
    return push_ann_val_ctx(vm, f, &av, rp, boxed) == 0 ? 0 : -1;
}
static int push_method_annotation_default(Vm *vm, Frame *f, LoadedClass *lc, int mi, const char *rp) {
    AnnVal av;
    int lr = load_method_annotation_default(vm, lc, mi, &av);
    if (lr != 0) return lr;
    return push_ann_val(vm, f, &av, rp) == 0 ? 0 : -1;
}
int make_empty_annotation_array(Vm *vm);
int build_annotation_array(Vm *vm, LoadedClass *lc, int is_method, int mi) {
    if (!lc) return make_empty_annotation_array(vm);
    int *manns = NULL, *fanns = NULL;
    ClassReflCache *rc = refl_cache_get(vm, lc, NULL, &manns, &fanns);
    if (rc) {
        if (is_method == 0 && rc->class_ann_h >= 0)
            return shallow_clone_ref_array(vm, rc->class_ann_h);
        if (is_method == 1 && mi >= 0 && mi < rc->methods_cap && manns[mi] >= 0)
            return shallow_clone_ref_array(vm, manns[mi]);
        if (is_method == 2 && mi >= 0 && mi < rc->fields_cap && fanns[mi] >= 0)
            return shallow_clone_ref_array(vm, fanns[mi]);
    }
    int hs[64]; int n = 0;
    size_t apos = 0; int ac = 0;
    int frc = ard_find_attrs(lc, is_method, mi, &apos, &ac);
    if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[ann-build] %s meth=%d mi=%d rc=%d ac=%d len=%zu\n", lc?lc->name:"null", is_method, mi, frc, ac, lc?lc->bytes_len:0);
    if (frc == 0) {
        AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 }; /* skip attr count */
        for (int ai = 0; ai < ac && !r.err; ai++) {
            uint16_t an = ard_u2(&r); uint32_t alen = ard_u4(&r);
            size_t end = r.pos + alen;
            const char *aname = cf_utf8(&lc->cf, an);
            if (aname && strcmp(aname, "RuntimeVisibleAnnotations") == 0 && end <= r.len) {
                AnnRd ar = { lc->bytes, end, r.pos, 0 };
                uint16_t na = ard_u2(&ar);
                for (int j = 0; j < na && !ar.err && n < 64; j++) {
                    uint16_t ti = ard_u2(&ar);
                    int ah = -1;
                    if (build_ann_obj(vm, lc, &ar, ti, &ah) != 0) return -1;
                    Obj *ao = heap_at(vm, ah);
                    if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[ann] %s%s -> %s (%d attrs)\n", lc->name ? lc->name : "?", is_method ? "#method" : "", ao->elem_cls ? ao->elem_cls : "?", ao->anno ? ao->anno->n : 0);
                    hs[n++] = ah;
                }
            }
            r.pos = end;
        }
    }
    int ah;
    if (n == 0) {
        ah = make_empty_annotation_array(vm);
        if (ah < 0) return -1;
    } else {
        ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = heap_at(vm, ah);
        ao->length = n;
        ao->elem_kind = OBJ_ANNOTATION;
        ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
        ao->refs = malloc((size_t)n * sizeof(int32_t));
        if (!ao->refs) return -1;
        for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    }
    /* build_ann_obj 内可能嵌套触发其他类加载，但 lc 自身方法数不变，重新取一次指针写入缓存 */
    rc = refl_cache_get(vm, lc, NULL, &manns, &fanns);
    if (rc) {
        if (is_method == 0) rc->class_ann_h = ah;
        else if (is_method == 1 && mi >= 0 && mi < rc->methods_cap) manns[mi] = ah;
        else if (is_method == 2 && mi >= 0 && mi < rc->fields_cap) fanns[mi] = ah;
        if (n > 0) return shallow_clone_ref_array(vm, ah);
    }
    return ah;
}
/* 解析一段 ParameterAnnotations 中的注解列表（入口指向 u2 num_annotations）。 */
static int parse_param_ann_list(Vm *vm, LoadedClass *lc, AnnRd *r, int *out_h) {
    uint16_t na = ard_u2(r);
    int hs[64]; int n = 0;
    for (int j = 0; j < na && !r->err && n < 64; j++) {
        uint16_t ti = ard_u2(r);
        int ah = -1;
        if (build_ann_obj(vm, lc, r, ti, &ah) != 0) return -1;
        hs[n++] = ah;
    }
    if (r->err) return -1;
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATION;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    *out_h = ah;
    return 0;
}
/* Executable.getParameterAnnotations()：按描述符参数个数构造 Annotation[][]，
   每个参数从 RuntimeVisibleParameterAnnotations 读取该下标的注解。 */
int build_parameter_annotations_matrix(Vm *vm, LoadedClass *lc, int is_method,
                                              int mi, int param_count) {
    int count = param_count > 0 ? param_count : 0;
    int *rows = count > 0 ? malloc((size_t)count * sizeof(int)) : NULL;
    if (count > 0 && !rows) return -1;
    for (int i = 0; i < count; i++) {
        rows[i] = make_empty_annotation_array(vm);
        if (rows[i] < 0) { free(rows); return -1; }
    }
    size_t apos = 0; int ac = 0;
    if (lc && lc->bytes && ard_find_attrs(lc, is_method, mi, &apos, &ac) == 0) {
        AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
        for (int ai = 0; ai < ac && !r.err; ai++) {
            uint16_t an = ard_u2(&r);
            uint32_t alen = ard_u4(&r);
            size_t end = r.pos + alen;
            const char *aname = cf_utf8(&lc->cf, an);
            if (aname && strcmp(aname, "RuntimeVisibleParameterAnnotations") == 0 && end <= r.len) {
                AnnRd pr = { lc->bytes, end, r.pos, 0 };
                uint8_t np = ard_u1(&pr);
                for (int pi = 0; pi < (int)np && !pr.err; pi++) {
                    int row_h = -1;
                    if (parse_param_ann_list(vm, lc, &pr, &row_h) != 0) {
                        free(rows);
                        return -1;
                    }
                    if (pi < count) rows[pi] = row_h;
                }
            }
            r.pos = end;
        }
    }
    int oh = heap_alloc(vm, OBJ_REF_ARRAY);
    if (oh < 0) { free(rows); return -1; }
    Obj *oo = heap_at(vm, oh);
    oo->length = count;
    oo->elem_kind = OBJ_REF_ARRAY;
    oo->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    oo->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    if (!oo->refs) { free(rows); return -1; }
    for (int i = 0; i < count; i++) oo->refs[i] = rows[i];
    free(rows);
    return oh;
}
/* Parameter.getDeclaredAnnotations()/getAnnotations()：取宿主可执行对象对应下标的注解。 */
int build_parameter_reflect_annotations(Vm *vm, Obj *po) {
    Obj *host = po ? heap_get(vm, po->native_fd) : NULL;
    LoadedClass *lc = host ? host->owner_lc : NULL;
    int is_method = host && host->kind == OBJ_METHOD;
    if (!lc || !host || (!is_method && host->kind != OBJ_CONSTRUCTOR))
        return make_empty_annotation_array(vm);
    int apos = 0; int ac = 0;
    size_t attr_start = 0; int attr_count = 0;
    if (ard_find_attrs(lc, 1, host->length, &attr_start, &attr_count) != 0)
        return make_empty_annotation_array(vm);
    AnnRd r = { lc->bytes, lc->bytes_len, attr_start + 2, 0 };
    for (int ai = 0; ai < attr_count && !r.err; ai++) {
        uint16_t an = ard_u2(&r);
        uint32_t alen = ard_u4(&r);
        size_t end = r.pos + alen;
        const char *aname = cf_utf8(&lc->cf, an);
        if (aname && strcmp(aname, "RuntimeVisibleParameterAnnotations") == 0 && end <= r.len) {
            AnnRd pr = { lc->bytes, end, r.pos, 0 };
            uint8_t np = ard_u1(&pr);
            for (int pi = 0; pi < (int)np && !pr.err; pi++) {
                int row_h = -1;
                if (parse_param_ann_list(vm, lc, &pr, &row_h) != 0) return -1;
                if (pi == po->native_aux) return row_h;
            }
            return make_empty_annotation_array(vm);
        }
        r.pos = end;
    }
    (void)apos; (void)ac;
    return make_empty_annotation_array(vm);
}
/* 跳过 RuntimeVisibleTypeAnnotations 的 target_info（同时取出形参下标）。 */
static int type_anno_skip_target(AnnRd *r, uint8_t tt, int *param_idx) {
    switch (tt) {
    case 0x00: case 0x01: ard_skip(r, 1); break;
    case 0x10: ard_skip(r, 2); break;
    case 0x11: case 0x12: ard_skip(r, 2); break;
    case 0x13: case 0x14: case 0x15: break;
    case 0x16: {
        int pi = (int)ard_u1(r);
        if (param_idx) *param_idx = pi;
        break;
    }
    case 0x17: ard_skip(r, 2); break;
    case 0x40: case 0x41: {
        uint16_t len = ard_u2(r);
        ard_skip(r, (size_t)len * 6);
        break;
    }
    case 0x42: ard_skip(r, 2); break;
    case 0x43: case 0x44: case 0x45: case 0x46: ard_skip(r, 2); break;
    case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B: ard_skip(r, 3); break;
    default: r->err = 1; break;
    }
    if (!r->err) {
        uint8_t path_len = ard_u1(r);
        ard_skip(r, (size_t)path_len * 2);
    }
    return r->err ? -1 : 0;
}
/* Parameter.getAnnotatedType()：收集 RuntimeVisibleTypeAnnotations 中
   目标为 METHOD_FORMAL_PARAMETER 且 param_index 匹配该参数的注解。 */
static int build_method_param_type_annotations(Vm *vm, LoadedClass *lc, int mi, int pidx) {
    int hs[64]; int n = 0;
    if (!lc) return make_empty_annotation_array(vm);
    size_t apos = 0; int ac = 0;
    if (ard_find_attrs(lc, 1, mi, &apos, &ac) == 0) {
        AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
        for (int ai = 0; ai < ac && !r.err; ai++) {
            uint16_t an = ard_u2(&r);
            uint32_t alen = ard_u4(&r);
            size_t end = r.pos + alen;
            const char *aname = cf_utf8(&lc->cf, an);
            if (aname && strcmp(aname, "RuntimeVisibleTypeAnnotations") == 0 && end <= r.len) {
                AnnRd tr = { lc->bytes, end, r.pos, 0 };
                uint16_t na = ard_u2(&tr);
                for (int j = 0; j < na && !tr.err; j++) {
                    uint8_t tt = ard_u1(&tr);
                    int pidx2 = -1;
                    if (type_anno_skip_target(&tr, tt, &pidx2) != 0) break;
                    uint16_t ti = ard_u2(&tr);
                    int ah = -1;
                    if (build_ann_obj(vm, lc, &tr, ti, &ah) != 0) return -1;
                    if (tt == 0x16 && pidx2 == pidx && n < 64) hs[n++] = ah;
                }
            }
            r.pos = end;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATION;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}
int build_parameter_type_annotations(Vm *vm, Obj *po) {
    Obj *host = po ? heap_get(vm, po->native_fd) : NULL;
    LoadedClass *lc = host ? host->owner_lc : NULL;
    if (!lc || !host || (host->kind != OBJ_METHOD && host->kind != OBJ_CONSTRUCTOR))
        return make_empty_annotation_array(vm);
    return build_method_param_type_annotations(vm, lc, host->length, po->native_aux);
}
int find_annotation_in_array(Vm *vm, int arr_h, const char *want) {
    if (arr_h < 0 || !want) return -1;
    Obj *aa = heap_get(vm, arr_h);
    for (int i = 0; aa && aa->kind == OBJ_REF_ARRAY && i < aa->length; i++) {
        Obj *ann = heap_get(vm, aa->refs[i]);
        if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) return aa->refs[i];
    }
    return -1;
}

int make_empty_ref_array(Vm *vm, const char *elem_cls) {
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = 0;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str(elem_cls);
    ao->refs = malloc(sizeof(int32_t));
    return ao->refs ? ah : -1;
}
int make_declared_classes_array(Vm *vm, LoadedClass *lc) {
    int hs[64]; int n = 0;
    if (lc && lc->bytes && lc->bytes_len) {
        size_t apos = 0; int ac = 0;
        if (ard_find_attrs(lc, 0, 0, &apos, &ac) == 0 && ac > 0) {
            AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
            for (int ai = 0; ai < ac && !r.err; ai++) {
                uint16_t an = ard_u2(&r); uint32_t alen = ard_u4(&r);
                size_t end = r.pos + alen;
                const char *aname = cf_utf8(&lc->cf, an);
                if (aname && strcmp(aname, "InnerClasses") == 0 && end <= r.len) {
                    AnnRd ir = { lc->bytes, end, r.pos, 0 };
                    uint16_t cnt = ard_u2(&ir);
                    for (int i = 0; i < cnt && !ir.err && n < 64; i++) {
                        uint16_t inner_i = ard_u2(&ir);
                        uint16_t outer_i = ard_u2(&ir);
                        (void)ard_u2(&ir);
                        (void)ard_u2(&ir);
                        if (outer_i == 0) continue;
                        const char *outer = cp_class_utf8(&lc->cf, outer_i);
                        if (!outer || strcmp(outer, lc->name) != 0) continue;
                        const char *inner = cp_class_utf8(&lc->cf, inner_i);
                        if (!inner) continue;
                        int ch = intern_class_obj(vm, inner);
                        if (ch < 0) return -1;
                        hs[n++] = ch;
                    }
                }
                r.pos = end;
            }
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_CLASS;
    ao->elem_cls = vm_dup_str("java/lang/Class");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}
int static_ref_field_value(Vm *vm, const char *cls, const char *fld) {
    if (!vm->loader || !cls || !fld) return -1;
    LoadedClass *lc = cl_load(vm->loader, cls);
    if (!lc) return -1;
    if (ensure_initialized(vm, lc) != 0) return -1;
    for (uint16_t i = 0; i < lc->cf.fields_count; i++) {
        const char *fn = cf_utf8(&lc->cf, lc->cf.fields[i].name_index);
        if (fn && strcmp(fn, fld) == 0) {
            int ss = static_slot_index(&lc->cf, (int)i);
            if (ss >= 0 && lc->statics && lc->statics[ss].kind == VAL_REF) return lc->statics[ss].data;
        }
    }
    return -1;
}

int push_default_for_desc(Vm *vm, Frame *f, const char *rp) {
    if (!rp || !rp[0]) rp = "V";
    if (*rp == 'Z' || *rp == 'B' || *rp == 'C' || *rp == 'S' || *rp == 'I') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(0);
        return 0;
    }
    if (*rp == 'J') return push_long(f, 0);
    if (*rp == 'D') return push_double(f, 0.0);
    if (*rp == 'F') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_float(0.0f);
        return 0;
    }
    if (*rp == '[') {
        static char *akeys[32]; static int ahands[32]; static int an = 0;
        for (int ci = 0; ci < an; ci++) {
            if (akeys[ci] && strcmp(akeys[ci], rp) == 0) {
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_ref(ahands[ci]);
                return 0;
            }
        }
        const char *comp = rp + 1;
        int ah = -1;
        if (*comp == 'L') {
            const char *e = strchr(comp, ';');
            if (e) {
                char nb[256]; size_t n = (size_t)(e - comp - 1);
                if (n < sizeof(nb)) {
                    memcpy(nb, comp + 1, n); nb[n] = 0;
                    ah = heap_alloc(vm, OBJ_REF_ARRAY);
                    if (ah < 0) return -1;
                    Obj *ao = heap_at(vm, ah);
                    ao->length = 0; ao->elem_kind = OBJ_INSTANCE; ao->elem_cls = vm_dup_str(nb);
                    ao->refs = malloc(sizeof(int32_t));
                }
            }
        } else if (*comp == 'I' && !comp[1]) {
            ah = heap_alloc(vm, OBJ_INT_ARRAY);
            if (ah >= 0) { Obj *ao = heap_at(vm, ah); ao->length = 0; ao->ints = malloc(sizeof(int32_t)); }
        } else {
            ah = heap_alloc(vm, OBJ_REF_ARRAY);
            if (ah >= 0) { Obj *ao = heap_at(vm, ah); ao->length = 0; ao->elem_kind = OBJ_INSTANCE; ao->elem_cls = vm_dup_str(comp); ao->refs = malloc(sizeof(int32_t)); }
        }
        if (ah < 0) return -1;
        if (an < 32) { size_t rl = strlen(rp); akeys[an] = (char*)malloc(rl + 1); memcpy(akeys[an], rp, rl + 1); ahands[an] = ah; an++; }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 0;
    }
    if (*rp == 'L') {
        const char *e = strchr(rp, ';');
        size_t n = e ? (size_t)(e - rp - 1) : 0;
        if (n == 16 && strncmp(rp + 1, "java/lang/Class", 15) == 0) {
            int ch = intern_class_obj(vm, "java/lang/annotation/Annotation");
            if (ch < 0) return -1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(ch);
            return 0;
        }
        if (n == 16 && strncmp(rp + 1, "java/lang/String", 16) == 0) {
            int sh = string_alloc(vm, "", 0);
            if (sh < 0) return -1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(sh);
            return 0;
        }
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_null();
    return 0;
}

int make_method_obj(Vm *vm, LoadedClass *lc, int mi) {
    if (!lc || mi < 0 || mi >= (int)lc->cf.methods_count) return -1;
    int *mobjs = NULL;
    ClassReflCache *rc = refl_cache_get(vm, lc, &mobjs, NULL, NULL);
    if (rc && mobjs[mi] >= 0) return mobjs[mi];
    int h = heap_alloc(vm, OBJ_METHOD);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->elem_cls = vm_dup_str(lc->name);
    o->text = cf_utf8(&lc->cf, lc->cf.methods[mi].name_index);
    o->field_desc = cf_utf8(&lc->cf, lc->cf.methods[mi].desc_index);
    o->length = mi;
    o->cp_index = lc->cf.methods[mi].access_flags;
    o->owner_lc = lc;
    if (rc) mobjs[mi] = h;
    return h;
}

int count_desc_params(const char *desc);
int param_type_name_matches(const char *desc_type, const char *cls_text);

static int method_match_at(Vm *vm, LoadedClass *c, uint16_t i, const char *mname,
                           int want_n, Obj *pva, int pub) {
    const char *mn = cf_utf8(&c->cf, c->cf.methods[i].name_index);
    if (!mn || !mname) return 0;
    /* 绝大多数方法名不是 <init>/<clinit>：先按首字符/内联比较匹配目标名，
       不匹配立即返回，避免每个方法两次 strcmp 的 DLL 调用开销。 */
    if (mn[0] != mname[0] || !csg_streq(mn + 1, mname + 1)) return 0;
    if (mn[0] == '<' && (csg_streq(mn, "<init>") || csg_streq(mn, "<clinit>"))) return 0;
    if (pub && !(c->cf.methods[i].access_flags & ACC_PUBLIC)) return 0;
    const char *cd = cf_utf8(&c->cf, c->cf.methods[i].desc_index);
    if (want_n >= 0) {
        if (count_desc_params(cd) != want_n) return 0;
        for (int pi = 0; pi < want_n; pi++) {
            char pt[256];
            if (param_desc_at(cd, pi, pt, sizeof(pt)) != 0) return 0;
            int ph = (pva && pva->refs) ? pva->refs[pi] : -1;
            Obj *pco = ph >= 0 ? heap_get(vm, ph) : NULL;
            const char *pcn = (pco && pco->kind == OBJ_CLASS) ? pco->text : NULL;
            if (!param_type_name_matches(pt, pcn)) return 0;
        }
    }
    return 1;
}

static int find_method_in_single_lc(Vm *vm, LoadedClass *c, const char *mname,
                                    int want_n, Obj *pva, int pub) {
    int fallback_bridge = -1;
    if (!c) return -1;
    if (mname && !c->refl_cache) refl_cache_get(vm, c, NULL, NULL, NULL);
    int *midx_next = NULL, *midx_buckets = NULL, nb = 0;
    if (mname && c->refl_cache &&
        refl_midx_arrays((ClassReflCache *)c->refl_cache, &midx_next, &midx_buckets, &nb)) {
        int b = (int)(refl_name_hash(mname) & (uint32_t)(nb - 1));
        for (int i = midx_buckets[b]; i >= 0; i = midx_next[i]) {
            if ((uint16_t)i >= c->cf.methods_count) continue;
            if (!method_match_at(vm, c, (uint16_t)i, mname, want_n, pva, pub)) continue;
            if (!(c->cf.methods[i].access_flags & 0x0040)) return i; /* 非 ACC_BRIDGE 优先 */
            if (fallback_bridge < 0) fallback_bridge = i;
        }
        return fallback_bridge;
    }
    for (uint16_t i = 0; i < c->cf.methods_count; i++) {
        if (!method_match_at(vm, c, i, mname, want_n, pva, pub)) continue;
        if (!(c->cf.methods[i].access_flags & 0x0040)) return (int)i; /* 非 ACC_BRIDGE 优先 */
        if (fallback_bridge < 0) fallback_bridge = (int)i;
    }
    return fallback_bridge;
}

static int collect_all_ifaces_bfs(Vm *vm, LoadedClass *root, LoadedClass **out, int cap) {
    int n = 0;
    if (!vm || !vm->loader || !root || cap <= 0) return 0;
    int guard = 0;
    for (LoadedClass *c = root; c && guard++ < 64; c = ensure_super(vm, c)) {
        for (uint16_t k = 0; k < c->cf.interfaces_count; k++) {
            const char *inm = cp_class_utf8(&c->cf, c->cf.interfaces[k]);
            LoadedClass *ifc = inm ? cl_load(vm->loader, inm) : NULL;
            if (!ifc) continue;
            int dup = 0;
            for (int j = 0; j < n; j++) if (out[j] == ifc) { dup = 1; break; }
            if (!dup && n < cap) out[n++] = ifc;
        }
    }
    for (int qi = 0; qi < n; qi++) {
        LoadedClass *ic = out[qi];
        for (uint16_t k = 0; k < ic->cf.interfaces_count; k++) {
            const char *inm = cp_class_utf8(&ic->cf, ic->cf.interfaces[k]);
            LoadedClass *sub = inm ? cl_load(vm->loader, inm) : NULL;
            if (!sub) continue;
            int dup = 0;
            for (int j = 0; j < n; j++) if (out[j] == sub) { dup = 1; break; }
            if (!dup && n < cap) out[n++] = sub;
        }
    }
    return n;
}

/* Class.getMethod/getDeclaredMethod 查找结果缓存：同一 (类, 方法名, 参数类型列表,
   public-only) 在 Spring 反射扫描中会被重复查找成千上万次，原先每次都要线性扫
   方法表并逐个解析描述符（count_desc_params/param_desc_at）。 */
#define REFL_MCACHE_SIZE 8192u
#define REFL_MCACHE_NAME 96
#define REFL_MCACHE_SIG  192
typedef struct {
    uint64_t hash;
    Vm *vm;
    LoadedClass *self;
    LoadedClass *out_lc;
    int32_t mi;
    int32_t want_n;
    uint8_t pub;
    uint8_t used;
    char name[REFL_MCACHE_NAME];
    char sig[REFL_MCACHE_SIG];
} ReflMethodCacheEnt;
static ReflMethodCacheEnt g_refl_method_cache[REFL_MCACHE_SIZE];

static uint64_t refl_hash_key(Vm *vm, LoadedClass *self, const char *mname,
                              const char *sig, int want_n, int pub) {
    uint64_t h = 1469598103934665603ULL;
#define RH_MIX(x) do { h ^= (uint64_t)(uintptr_t)(x); h *= 1099511628211ULL; } while (0)
    RH_MIX(vm);
    RH_MIX(self);
    RH_MIX((uintptr_t)(uint32_t)want_n);
    RH_MIX((uintptr_t)(uint32_t)(pub ? 1 : 0));
    for (const unsigned char *p = (const unsigned char *)(mname ? mname : ""); *p; p++) {
        h ^= (uint64_t)*p; h *= 1099511628211ULL;
    }
    h ^= 0xffu; h *= 1099511628211ULL;
    for (const unsigned char *p = (const unsigned char *)sig; *p; p++) {
        h ^= (uint64_t)*p; h *= 1099511628211ULL;
    }
#undef RH_MIX
    return h;
}

int find_reflect_method(Vm *vm, LoadedClass *self, const char *mname,
                               int want_n, Obj *pva, int pub, LoadedClass **out_lc) {
    if (out_lc) *out_lc = NULL;
    if (!self) return -1;

    char sig[REFL_MCACHE_SIG];
    int cacheable = (mname && mname[0] && strlen(mname) < REFL_MCACHE_NAME && want_n >= 0);
    size_t sp = 0;
    sig[0] = 0;
    if (cacheable && want_n > 0) {
        if (!pva || !pva->refs) cacheable = 0;
        for (int i = 0; cacheable && i < want_n; i++) {
            int ph = pva->refs[i];
            Obj *pco = ph >= 0 ? heap_get(vm, ph) : NULL;
            if (!pco || pco->kind != OBJ_CLASS || !pco->text) { cacheable = 0; break; }
            size_t tl = strlen(pco->text);
            if (sp + tl + 2u >= sizeof(sig)) { cacheable = 0; break; }
            memcpy(sig + sp, pco->text, tl);
            sp += tl;
            sig[sp++] = '|';
            sig[sp] = 0;
        }
    }
    uint64_t h = 0;
    uint32_t ci = 0;
    if (cacheable) {
        h = refl_hash_key(vm, self, mname, sig, want_n, pub);
        ci = (uint32_t)(h & (REFL_MCACHE_SIZE - 1u));
        ReflMethodCacheEnt *e = &g_refl_method_cache[ci];
        if (e->used && e->hash == h && e->vm == vm && e->self == self &&
            e->want_n == want_n && (e->pub != 0) == (pub != 0) &&
            csg_streq(e->name, mname) && csg_streq(e->sig, sig)) {
            if (out_lc) *out_lc = e->out_lc;
            return (int)e->mi;
        }
    }

    int res = -1;
    LoadedClass *res_lc = NULL;
    if (!pub) {
        res = find_method_in_single_lc(vm, self, mname, want_n, pva, 0);
        if (res >= 0) res_lc = self;
    } else {
        int guard = 0;
        for (LoadedClass *c = self; c && guard++ < 64; c = ensure_super(vm, c)) {
            int mi = find_method_in_single_lc(vm, c, mname, want_n, pva, 1);
            if (mi >= 0) { res = mi; res_lc = c; break; }
        }
        if (res < 0) {
            LoadedClass *ifaces[256];
            int nif = collect_all_ifaces_bfs(vm, self, ifaces, 256);
            for (int k = 0; k < nif; k++) {
                int mi = find_method_in_single_lc(vm, ifaces[k], mname, want_n, pva, 1);
                if (mi >= 0) { res = mi; res_lc = ifaces[k]; break; }
            }
        }
    }
    /* 同时缓存成功与失败结果：反射扫描里大量“唯一组合”每次都 miss，
       负缓存可避免对同一不存在的签名反复线性扫描整个类层次。 */
    if (cacheable && ((res >= 0 && res_lc) || res < 0)) {
        ReflMethodCacheEnt *e = &g_refl_method_cache[ci];
        e->hash = h;
        e->vm = vm;
        e->self = self;
        e->out_lc = res_lc;
        e->mi = res;
        e->want_n = want_n;
        e->pub = (uint8_t)(pub ? 1 : 0);
        e->used = 1;
        size_t nl = strlen(mname);
        if (nl >= sizeof(e->name)) nl = sizeof(e->name) - 1;
        memcpy(e->name, mname, nl); e->name[nl] = 0;
        size_t sl = strlen(sig);
        if (sl >= sizeof(e->sig)) sl = sizeof(e->sig) - 1;
        memcpy(e->sig, sig, sl); e->sig[sl] = 0;
    }
    if (res >= 0 && out_lc) *out_lc = res_lc;
    return res;
}

int make_empty_annotation_array(Vm *vm);
int make_method_array(Vm *vm, LoadedClass *lc, int public_only, int include_super) {
    if (!lc) {
        refl_ensure_empty_vm(vm);
        if (g_empty_meth_arr_h >= 0) return g_empty_meth_arr_h;
        int ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = heap_at(vm, ah);
        ao->length = 0;
        ao->elem_kind = OBJ_METHOD;
        ao->elem_cls = vm_dup_str("java/lang/reflect/Method");
        ao->refs = malloc(sizeof(int32_t));
        if (!ao->refs) return -1;
        g_empty_meth_arr_h = ah;
        return ah;
    }
    int cache_slot = (!public_only && !include_super) ? 1
                   : (public_only && include_super) ? 2 : 0;
    if (cache_slot) {
        ClassReflCache *rc = refl_cache_get(vm, lc, NULL, NULL, NULL);
        if (rc) {
            int proto = (cache_slot == 1) ? rc->decl_methods_h : rc->pub_methods_h;
            if (proto >= 0) return shallow_clone_ref_array(vm, proto);
        }
    }
    int hs[2048]; int n = 0;
    /* 记录每个已收集方法的 (声明类, 下标)，用于接口方法与已收集方法同签名时去重
     * （JDK 的 getMethods 不会同时返回被实现类覆盖的接口抽象方法）。 */
    LoadedClass *hc[2048]; uint16_t hix[2048];
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = (include_super ? ensure_super(vm, c) : NULL)) {
        for (uint16_t i = 0; i < c->cf.methods_count && n < 2048; i++) {
            const char *mn = cf_utf8(&c->cf, c->cf.methods[i].name_index);
            if (!mn || strcmp(mn, "<init>") == 0 || strcmp(mn, "<clinit>") == 0) continue;
            if (public_only && !(c->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
            int h = make_method_obj(vm, c, (int)i);
            if (h < 0) return -1;
            hc[n] = c; hix[n] = i;
            hs[n++] = h;
        }
    }
    if (include_super && lc) {
        LoadedClass *ifaces[256];
        int nif = collect_all_ifaces_bfs(vm, lc, ifaces, 256);
        for (int k = 0; k < nif && n < 2048; k++) {
            LoadedClass *ic = ifaces[k];
            for (uint16_t i = 0; i < ic->cf.methods_count && n < 2048; i++) {
                const char *mn = cf_utf8(&ic->cf, ic->cf.methods[i].name_index);
                if (!mn || strcmp(mn, "<init>") == 0 || strcmp(mn, "<clinit>") == 0) continue;
                if (public_only && !(ic->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
                if (ic->cf.methods[i].access_flags & ACC_STATIC) continue; /* 接口 static 方法不随 getMethods 继承 */
                const char *idsc = cf_utf8(&ic->cf, ic->cf.methods[i].desc_index);
                int dup = 0;
                for (int q = 0; q < n && !dup; q++) {
                    const char *qn = cf_utf8(&hc[q]->cf, hc[q]->cf.methods[hix[q]].name_index);
                    const char *qd = cf_utf8(&hc[q]->cf, hc[q]->cf.methods[hix[q]].desc_index);
                    if (qn && qd && idsc && strcmp(qn, mn) == 0 && strcmp(qd, idsc) == 0) dup = 1;
                }
                if (dup) continue;
                int h = make_method_obj(vm, ic, (int)i);
                if (h < 0) return -1;
                hc[n] = ic; hix[n] = i;
                hs[n++] = h;
            }
        }
    }
    int ah;
    if (n == 0) {
        refl_ensure_empty_vm(vm);
        if (g_empty_meth_arr_h < 0) {
            int eh = heap_alloc(vm, OBJ_REF_ARRAY);
            if (eh < 0) return -1;
            Obj *eo = heap_at(vm, eh);
            eo->length = 0;
            eo->elem_kind = OBJ_METHOD;
            eo->elem_cls = vm_dup_str("java/lang/reflect/Method");
            eo->refs = malloc(sizeof(int32_t));
            if (!eo->refs) return -1;
            g_empty_meth_arr_h = eh;
        }
        ah = g_empty_meth_arr_h;
    } else {
        ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = heap_at(vm, ah);
        ao->length = n;
        ao->elem_kind = OBJ_METHOD;
        ao->elem_cls = vm_dup_str("java/lang/reflect/Method");
        ao->refs = malloc((size_t)n * sizeof(int32_t));
        if (!ao->refs) return -1;
        for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    }
    if (cache_slot) {
        ClassReflCache *rc = refl_cache_get(vm, lc, NULL, NULL, NULL);
        if (rc) {
            if (cache_slot == 1) rc->decl_methods_h = ah;
            else rc->pub_methods_h = ah;
            return shallow_clone_ref_array(vm, ah);
        }
    }
    return ah;
}

int desc_return_to_class_name(const char *desc, char *buf, size_t cap) {
    if (!desc) return -1;
    const char *p = strchr(desc, ')');
    if (!p || !p[1]) return -1;
    return desc_to_class_name(p + 1, buf, cap);
}

int make_empty_annotation_array(Vm *vm) {
    refl_ensure_empty_vm(vm);
    if (g_empty_ann_arr_h >= 0) return g_empty_ann_arr_h;
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = 0;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc(sizeof(int32_t));
    if (!ao->refs) return -1;
    g_empty_ann_arr_h = ah;
    return ah;
}

int filter_annotation_array_by_type(Vm *vm, int src_h, const char *want) {
    Obj *src = src_h >= 0 ? heap_get(vm, src_h) : NULL;
    int hs[64]; int n = 0;
    if (src && src->refs && want) {
        for (int i = 0; i < src->length && n < 64; i++) {
            Obj *a = heap_get(vm, src->refs[i]);
            if (a && a->kind == OBJ_ANNOTATION && a->elem_cls && strcmp(a->elem_cls, want) == 0)
                hs[n++] = src->refs[i];
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATION;
    ao->elem_cls = vm_dup_str((want && want[0]) ? want : "java/lang/annotation/Annotation");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

#define CTOR_OBJ_CACHE_SIZE 1024u
typedef struct {
    Vm *vm;
    LoadedClass *lc;
    int32_t mi;
    int32_t h;
} CtorObjCacheEnt;
static CtorObjCacheEnt g_ctor_obj_cache[CTOR_OBJ_CACHE_SIZE];

int make_ctor_obj(Vm *vm, LoadedClass *lc, int mi) {
    if (!lc || mi < 0 || mi >= (int)lc->cf.methods_count) return -1;
    uint32_t slot = (uint32_t)((((uintptr_t)lc >> 4) ^ ((uintptr_t)mi * 2654435761u)) &
                                (CTOR_OBJ_CACHE_SIZE - 1u));
    CtorObjCacheEnt *ce = &g_ctor_obj_cache[slot];
    if (ce->vm == vm && ce->lc == lc && ce->mi == mi && ce->h >= 0) return ce->h;
    int h = heap_alloc(vm, OBJ_CONSTRUCTOR);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->elem_cls = vm_dup_str(lc->name);
    o->text = "<init>";
    o->field_desc = cf_utf8(&lc->cf, lc->cf.methods[mi].desc_index);
    o->length = mi;
    o->cp_index = lc->cf.methods[mi].access_flags;
    o->owner_lc = lc;
    ce->vm = vm;
    ce->lc = lc;
    ce->mi = mi;
    ce->h = h;
    return h;
}

int count_desc_params(const char *desc) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1; int n = 0;
    while (*p && *p != ')') {
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        n++;
    }
    return n;
}

int param_type_name_matches(const char *desc_type, const char *cls_text) {
    if (!desc_type || !cls_text) return 0;
    char want[512];
    if (desc_type[0] == 'L') {
        const char *s = desc_type + 1, *e = strchr(s, ';');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n >= sizeof(want)) n = sizeof(want) - 1;
        memcpy(want, s, n); want[n] = 0;
    } else if (desc_type[0] == '[') {
        snprintf(want, sizeof(want), "%s", desc_type);
    } else {
        const char *pn = NULL;
        switch (desc_type[0]) {
            case 'Z': pn = "boolean"; break;
            case 'B': pn = "byte"; break;
            case 'C': pn = "char"; break;
            case 'S': pn = "short"; break;
            case 'I': pn = "int"; break;
            case 'J': pn = "long"; break;
            case 'F': pn = "float"; break;
            case 'D': pn = "double"; break;
            case 'V': pn = "void"; break;
            default: pn = ""; break;
        }
        snprintf(want, sizeof(want), "%s", pn);
    }
    char got[512]; size_t gi = 0;
    for (const char *q = cls_text; *q && gi + 1 < sizeof(got); q++)
        got[gi++] = (*q == '.') ? '/' : *q;
    got[gi] = 0;
    char wantn[512]; size_t wi = 0;
    for (const char *q = want; *q && wi + 1 < sizeof(wantn); q++)
        wantn[wi++] = (*q == '.') ? '/' : *q;
    wantn[wi] = 0;
    return strcmp(wantn, got) == 0;
}

int param_desc_at(const char *desc, int idx, char *out, size_t cap) {
    if (!desc || desc[0] != '(' || idx < 0) return -1;
    const char *p = desc + 1; int n = 0;
    while (*p && *p != ')') {
        const char *start = p;
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        if (n == idx) {
            size_t len = (size_t)(p - start);
            if (len >= cap) len = cap - 1;
            memcpy(out, start, len); out[len] = 0;
            return 0;
        }
        n++;
    }
    return -1;
}

/* 为一组可执行对象句柄构造 java.lang.reflect.Parameter[]；每个 Parameter 是
   轻量对象：elem_cls/text/field_desc/length/cp_index 与宿主可执行对象一致，
   native_fd 存宿主句柄，native_aux 存参数下标。Spring 7.1 的
   MethodParameter.getParameter() / Nullness.forMethodParameter 会按索引读取。 */
int make_parameter_array(Vm *vm, int parent_h) {
    Obj *ex = heap_get(vm, parent_h);
    int n = (ex && ex->field_desc) ? count_desc_params(ex->field_desc) : 0;
    if (n < 0) n = 0;
    int hs[64]; int m = 0;
    for (int i = 0; i < n && m < 64; i++) {
        int ph = heap_alloc(vm, OBJ_PARAMETER);
        if (ph < 0) return -1;
        Obj *po = heap_at(vm, ph);
        po->elem_cls = vm_dup_str(ex->elem_cls ? ex->elem_cls : "");
        po->text = ex->text;
        po->field_desc = ex->field_desc;
        po->length = ex->length;
        po->cp_index = ex->cp_index;
        po->native_fd = parent_h;
        po->native_aux = i;
        hs[m++] = ph;
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = m;
    ao->elem_kind = OBJ_PARAMETER;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Parameter");
    ao->refs = malloc((size_t)(m > 0 ? m : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < m; i++) ao->refs[i] = hs[i];
    return ah;
}

/* 比较两个反射 Method/Constructor 是否指向同一个类里的同一个方法。 */
int reflect_exec_equal(Vm *vm, Obj *a, Obj *b) {
    (void)vm;
    if (a == b) return 1;
    if (!a || !b || a->kind != b->kind) return 0;
    if (a->length != b->length) return 0;
    if (!a->elem_cls || !b->elem_cls || strcmp(a->elem_cls, b->elem_cls) != 0) return 0;
    if (a->field_desc && b->field_desc && strcmp(a->field_desc, b->field_desc) != 0) return 0;
    return 1;
}
int reflect_exec_hash(Obj *p) {
    if (!p) return 0;
    /* Method/Field/Constructor 的 hashCode 在 AOP 扫描里被 ConcurrentReferenceHashMap 等
       高频调用；首次计算后缓存在 native_handle（该字段对反射对象未被占用，-1=未缓存；
       结果非负，不会与哨兵冲突）。 */
    if (p->native_handle >= 0) return (int)p->native_handle;
    unsigned h = 5381u;
    const char *parts[2] = {
        p->elem_cls ? p->elem_cls : "",
        p->field_desc ? p->field_desc : ""
    };
    for (int k = 0; k < 2; k++)
        for (const char *q = parts[k]; *q; q++) h = h * 33u + (unsigned char)*q;
    h = h * 33u + (unsigned)(p->length + 1);
    int hv = (int)(h & 0x7fffffffu);
    p->native_handle = hv;
    return hv;
}
/* 比较两个反射 Parameter：同一可执行对象的同一参数下标即相等。 */
int parameter_reflect_equal(Vm *vm, Obj *a, Obj *b) {
    if (a == b) return 1;
    if (!a || !b || a->kind != OBJ_PARAMETER || b->kind != OBJ_PARAMETER) return 0;
    if (a->native_aux != b->native_aux) return 0;
    Obj *ha = heap_get(vm, a->native_fd);
    Obj *hb = heap_get(vm, b->native_fd);
    return reflect_exec_equal(vm, ha, hb);
}
int parameter_reflect_hash(Obj *p) {
    if (!p) return 0;
    if (p->native_handle >= 0) return (int)p->native_handle;
    unsigned h = 5381u;
    const char *parts[2] = {
        p->elem_cls ? p->elem_cls : "",
        p->field_desc ? p->field_desc : ""
    };
    for (int k = 0; k < 2; k++)
        for (const char *q = parts[k]; *q; q++) h = h * 33u + (unsigned char)*q;
    h = h * 33u + (unsigned)(p->length + 1);
    h = h * 33u + (unsigned)(p->native_aux + 1);
    int hv = (int)(h & 0x7fffffffu);
    p->native_handle = hv;
    return hv;
}

/* 优先从宿主方法/构造器的 MethodParameters 属性读取参数名。 */
const char *parameter_reflect_name(Vm *vm, Obj *po, int *present) {
    if (present) *present = 0;
    if (!vm || !po) return NULL;
    Obj *mo = heap_get(vm, po->native_fd);
    if (!mo || !mo->owner_lc) return NULL;
    LoadedClass *lc = mo->owner_lc;
    int mi = mo->length;
    if (mi < 0 || mi >= (int)lc->cf.methods_count) return NULL;
    const MethodInfo *m = &lc->cf.methods[mi];
    int pi = po->native_aux;
    if (pi < 0 || pi >= (int)m->mp_count || !m->mp_name_indices) return NULL;
    uint16_t ni = m->mp_name_indices[pi];
    if (!ni) return NULL;
    const char *nm = cf_utf8(&lc->cf, ni);
    if (!nm || !nm[0]) return NULL;
    if (present) *present = 1;
    return nm;
}

int make_annotated_type_obj(Vm *vm, const char *class_name) {
    int h = heap_alloc(vm, OBJ_ANNOTATED_TYPE);
    if (h < 0) return -1;
    heap_at(vm, h)->elem_cls = vm_dup_str((class_name && class_name[0]) ? class_name : "java/lang/Object");
    return h;
}

/* AnnotatedType[] 视图：每个元素是带 elem_cls 的轻量 AnnotatedType。 */
static int build_method_param_type_annotations(Vm *vm, LoadedClass *lc, int mi, int pidx);
int make_annotated_param_types_array(Vm *vm, LoadedClass *lc, int mi, const char *desc) {
    int hs[64]; int n = 0;
    const char *p = desc ? desc + 1 : NULL;
    while (p && *p && *p != ')' && n < 64) {
        const char *start = p;
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        size_t len = (size_t)(p - start);
        char tmp[256], cb[300];
        if (len >= sizeof(tmp)) return -1;
        memcpy(tmp, start, len); tmp[len] = 0;
        if (desc_to_class_name(tmp, cb, sizeof(cb)) != 0) continue;
        int th = make_annotated_type_obj(vm, cb);
        if (th < 0) return -1;
        int tah = build_method_param_type_annotations(vm, lc, mi, n);
        if (tah < 0) return -1;
        heap_at(vm, th)->native_aux = tah;
        hs[n++] = th;
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATED_TYPE;
    ao->elem_cls = vm_dup_str("java/lang/reflect/AnnotatedType");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

int make_ctor_array(Vm *vm, LoadedClass *lc, int public_only) {
    int hs[64]; int n = 0;
    if (lc) {
        for (uint16_t i = 0; i < lc->cf.methods_count && n < 64; i++) {
            const char *mn = cf_utf8(&lc->cf, lc->cf.methods[i].name_index);
            if (!mn || strcmp(mn, "<init>") != 0) continue;
            if (public_only && !(lc->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
            int h = make_ctor_obj(vm, lc, (int)i);
            if (h < 0) return -1;
            hs[n++] = h;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_CONSTRUCTOR;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Constructor");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

int invoke_ctor_sync(Vm *vm, LoadedClass *lc, const MethodInfo *m, int obj_h,
                            Value *args, int nargs) {
    if (!lc || !m || !m->code) return -1;
    int base = vm->frame_count;
    if (base >= FRAME_CAP - 2) return -1;
    Frame nf; memset(&nf, 0, sizeof(nf));
    if (frame_alloc_slots(&nf, m) != 0) return -1;
    nf.method = m; nf.clazz = &lc->cf; nf.owner = lc;
    nf.code = m->code; nf.code_len = m->code_len; nf.pc = 0;
    nf.sync_handle = -1; nf.caller_at = vm->cur_at;
    if (nf.locals_cap > 0) nf.locals[0] = v_ref(obj_h);
    const char *desc = cf_utf8(&lc->cf, m->desc_index);
    if (getenv("CSG_DEBUG_APP") && lc->name && strstr(lc->name, "EventPublishingRunListener")) {
        fprintf(stderr, "[ctor-app] %s nargs=%d", lc->name, nargs);
        for (int _i = 0; _i < nargs && _i < 4; _i++) {
            Obj *_ao = args[_i].kind == VAL_REF ? heap_get(vm, args[_i].data) : NULL;
            fprintf(stderr, " a%d(k=%d h=%d ok=%d cls=%s)", _i, (int)args[_i].kind, args[_i].data,
                    _ao ? (int)_ao->kind : -1, (_ao && _ao->inst_class && _ao->inst_class->name) ? _ao->inst_class->name : ((_ao&&_ao->kind==OBJ_CLASS&&_ao->text)?_ao->text:"?"));
        }
        fprintf(stderr, "\n");
        fprintf(stderr, "[ctor-stack]");
        for (int _fi = vm->frame_count - 1; _fi >= 0 && _fi >= vm->frame_count - 10; _fi--) {
            Frame *_df = &vm->frames[_fi];
            fprintf(stderr, " %s.%s(pc=%u)", (_df->owner && _df->owner->name) ? _df->owner->name : "?",
                    (_df->method && _df->clazz) ? cf_utf8(_df->clazz, _df->method->name_index) : "?", _df->pc);
        }
        fprintf(stderr, "\n");
    }
    const char *p = desc ? desc + 1 : NULL;
    int slot = 1, ai = 0;
    while (p && *p && *p != ')') {
        char t = *p;
        if (t == '[') { while (*p == '[') p++; }
        if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
        else if (*p) p++;
        if (slot >= nf.locals_cap) break;
        Value av;
        if (ai < nargs) av = args[ai];
        else if (t == 'J') av = v_long(0);
        else if (t == 'D') av = v_double(0.0);
        else if (t == 'F') av = v_float(0.0f);
        else if (t == 'L' || t == '[') av = v_null();
        else av = v_int(0);
        if (t == 'L' || t == '[') {
            if (av.kind != VAL_REF && av.kind != VAL_NULL) av = v_null();
        }
        ai++;
        if (t == 'J' || t == 'D') {
            nf.locals[slot++] = av;
            if (slot < nf.locals_cap) nf.locals[slot++] = v_top();
        } else {
            nf.locals[slot++] = av;
        }
    }
    uint32_t saved_at = vm->cur_at;
    unsigned long seq0 = exc_dispatch_seq_get();
    vm->frames[vm->frame_count++] = nf;
    int ir = exec_loop(vm, base);
    vm->cur_at = saved_at;
    if (ir != 0) return ir;
    if (vm->frame_count < base) return 2;
    if (exc_dispatch_seq_get() != seq0) {
        int hidx = exc_last_handler_idx_get();
        if (hidx >= 0 && hidx < base) return 2;
    }
    return 0;
}

/* Lookup.findConstructor 收到的 MethodType 通常是真实 JDK 对象；从其 ptypes
 * 字段拼出构造器描述符。ldc MethodType 则直接携带完整方法描述符。 */
int method_type_ctor_descriptor(Vm *vm, Value mtv, char *out, size_t cap) {
    if (!out || cap < 4) return -1;
    out[0] = 0;
    if (mtv.kind != VAL_REF) return -1;
    Obj *mt = heap_get(vm, mtv.data);
    if (!mt) return -1;

    if (mt->kind == OBJ_METHOD_TYPE && mt->text) {
        const char *op = strchr(mt->text, '(');
        const char *cp = op ? strchr(op, ')') : NULL;
        if (!op || !cp) return -1;
        size_t n = (size_t)(cp - op + 1);
        if (n + 2 > cap) return -1;
        memcpy(out, op, n);
        out[n] = 'V';
        out[n + 1] = 0;
        return 0;
    }

    if (mt->kind != OBJ_INSTANCE || !mt->inst_class) return -1;
    LoadedClass *mc = mt->inst_class;
    int fi = find_field_index(&mc->cf, "ptypes");
    if (fi < 0) return -1;
    int si = instance_base(vm, mc) + instance_slot_index(&mc->cf, fi);
    if (si < 0 || si >= mt->slot_count) return -1;
    Obj *arr = heap_get(vm, (int)mt->slots[si].data);
    if (!arr || !obj_is_ref_array(arr->kind) || !arr->refs) return -1;

    size_t k = 0;
    if (k + 1 >= cap) return -1;
    out[k++] = '(';
    for (int i = 0; i < arr->length; i++) {
        Obj *co = (arr->refs[i] >= 0) ? heap_get(vm, arr->refs[i]) : NULL;
        const char *tn = (co && co->text) ? co->text : "java/lang/Object";
        char part[600];
        if (!strcmp(tn, "boolean")) snprintf(part, sizeof(part), "Z");
        else if (!strcmp(tn, "byte")) snprintf(part, sizeof(part), "B");
        else if (!strcmp(tn, "char")) snprintf(part, sizeof(part), "C");
        else if (!strcmp(tn, "short")) snprintf(part, sizeof(part), "S");
        else if (!strcmp(tn, "int")) snprintf(part, sizeof(part), "I");
        else if (!strcmp(tn, "long")) snprintf(part, sizeof(part), "J");
        else if (!strcmp(tn, "float")) snprintf(part, sizeof(part), "F");
        else if (!strcmp(tn, "double")) snprintf(part, sizeof(part), "D");
        else if (tn[0] == '[') snprintf(part, sizeof(part), "%s", tn);
        else if (strlen(tn) == 1 && strchr("ZBCSIJFD", tn[0])) snprintf(part, sizeof(part), "%s", tn);
        else snprintf(part, sizeof(part), "L%s;", tn);

        size_t plen = strlen(part);
        if (k + plen + 3 >= cap) return -1;
        memcpy(out + k, part, plen);
        k += plen;
    }
    if (k + 3 >= cap) return -1;
    out[k++] = ')';
    out[k++] = 'V';
    out[k] = 0;
    return 0;
}

static void append_class_type_desc(const char *tn, char *part, size_t pcap) {
    if (!tn || !tn[0]) { snprintf(part, pcap, "Ljava/lang/Object;"); return; }
    if (!strcmp(tn, "void")) snprintf(part, pcap, "V");
    else if (!strcmp(tn, "boolean")) snprintf(part, pcap, "Z");
    else if (!strcmp(tn, "byte")) snprintf(part, pcap, "B");
    else if (!strcmp(tn, "char")) snprintf(part, pcap, "C");
    else if (!strcmp(tn, "short")) snprintf(part, pcap, "S");
    else if (!strcmp(tn, "int")) snprintf(part, pcap, "I");
    else if (!strcmp(tn, "long")) snprintf(part, pcap, "J");
    else if (!strcmp(tn, "float")) snprintf(part, pcap, "F");
    else if (!strcmp(tn, "double")) snprintf(part, pcap, "D");
    else if (tn[0] == '[') snprintf(part, pcap, "%s", tn);
    else if (strlen(tn) == 1 && strchr("VZBCSIJFD", tn[0])) snprintf(part, pcap, "%s", tn);
    else snprintf(part, pcap, "L%s;", tn);
}

int method_type_full_descriptor(Vm *vm, Value mtv, char *out, size_t cap) {
    if (!out || cap < 4) return -1;
    out[0] = 0;
    if (mtv.kind != VAL_REF) return -1;
    Obj *mt = heap_get(vm, mtv.data);
    if (!mt) return -1;
    if (mt->kind == OBJ_METHOD_TYPE && mt->text && mt->text[0] == '(') {
        snprintf(out, cap, "%s", mt->text);
        return 0;
    }
    if (mt->kind != OBJ_INSTANCE || !mt->inst_class) return -1;
    LoadedClass *mc = mt->inst_class;
    int pfi = find_field_index(&mc->cf, "ptypes");
    int rfi = find_field_index(&mc->cf, "rtype");
    if (pfi < 0 || rfi < 0) return -1;
    int psi = instance_base(vm, mc) + instance_slot_index(&mc->cf, pfi);
    int rsi = instance_base(vm, mc) + instance_slot_index(&mc->cf, rfi);
    if (psi < 0 || psi >= mt->slot_count || rsi < 0 || rsi >= mt->slot_count) return -1;
    Obj *arr = heap_get(vm, (int)mt->slots[psi].data);
    if (!arr || !obj_is_ref_array(arr->kind)) return -1;
    size_t k = 0;
    out[k++] = '(';
    for (int i = 0; i < arr->length; i++) {
        Obj *co = (arr->refs && arr->refs[i] >= 0) ? heap_get(vm, arr->refs[i]) : NULL;
        char part[600];
        append_class_type_desc((co && co->text) ? co->text : "java/lang/Object", part, sizeof(part));
        size_t plen = strlen(part);
        if (k + plen + 4 >= cap) return -1;
        memcpy(out + k, part, plen);
        k += plen;
    }
    out[k++] = ')';
    Obj *rco = (mt->slots[rsi].kind == VAL_REF && mt->slots[rsi].data >= 0) ? heap_get(vm, (int)mt->slots[rsi].data) : NULL;
    char rpart[600];
    append_class_type_desc((rco && rco->text) ? rco->text : "void", rpart, sizeof(rpart));
    size_t rlen = strlen(rpart);
    if (k + rlen + 1 >= cap) return -1;
    memcpy(out + k, rpart, rlen + 1);
    return 0;
}

int find_ctor_method_index(LoadedClass *lc, const char *desc) {
    if (!lc || !desc) return -1;
    for (int i = 0; i < (int)lc->cf.methods_count; i++) {
        const MethodInfo *m = &lc->cf.methods[i];
        const char *mn = cf_utf8(&lc->cf, m->name_index);
        const char *md = cf_utf8(&lc->cf, m->desc_index);
        if (mn && strcmp(mn, "<init>") == 0 && md && strcmp(md, desc) == 0)
            return i;
    }
    return -1;
}

int create_and_invoke_ctor(Vm *vm, LoadedClass *lc, int mi,
                                  Value *args, int nargs, int *obj_h) {
    if (obj_h) *obj_h = -1;
    if (!lc || mi < 0 || mi >= (int)lc->cf.methods_count) return -1;
    int eir = ensure_initialized(vm, lc);
    if (eir != 0) return eir;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *oo = heap_at(vm, h);
    oo->inst_class = lc;
    if (init_instance_slots(vm, oo, lc) != 0) return -1;
    int ir = invoke_ctor_sync(vm, lc, &lc->cf.methods[mi], h, args, nargs);
    if (ir != 0) return ir;
    if (obj_h) *obj_h = h;
    return 0;
}


int wrapper_field_to_value(Vm *vm, Obj *w, char want, Value *out) {
    memset(out, 0, sizeof(*out));
    if (!w || w->kind != OBJ_INSTANCE || !w->inst_class) return -1;
    LoadedClass *wc = w->inst_class;
    int fi = find_field_index(&wc->cf, "value");
    if (fi < 0) return -1;
    int si = instance_base(vm, wc) + instance_slot_index(&wc->cf, fi);
    if (si < 0 || si >= w->slot_count) return -1;
    ClValue *cv = &w->slots[si];
    char fd = 'I';
    const char *fdesc = cf_utf8(&wc->cf, wc->cf.fields[fi].desc_index);
    if (fdesc && fdesc[0]) fd = fdesc[0];
    char use = want ? want : fd;
    if (use == 'Z' || use == 'B' || use == 'C' || use == 'S' || use == 'I') {
        *out = v_int((int32_t)cv->data);
    } else if (use == 'J') {
        *out = v_long(cv->kind == VAL_LONG ? cv->ldata : (int64_t)cv->data);
    } else if (use == 'F') {
        float fv = cv->kind == VAL_FLOAT ? cv->fdata : (float)(cv->kind == VAL_DOUBLE ? cv->ddata : (double)cv->data);
        *out = v_float(fv);
    } else if (use == 'D') {
        double dv = cv->kind == VAL_DOUBLE ? cv->ddata : (cv->kind == VAL_FLOAT ? (double)cv->fdata : (double)cv->data);
        *out = v_double(dv);
    } else {
        *out = v_int((int32_t)cv->data);
    }
    return 0;
}
int invoke_method_sync(Vm *vm, LoadedClass *lc, const MethodInfo *m, int obj_h,
                              Value *args, int nargs, Value *ret_out) {
    if (!vm || !lc || !m || !m->code) return -1;
    int base = vm->frame_count;
    if (base < 1 || base >= FRAME_CAP - 2) return -1;
    Frame *caller = &vm->frames[base - 1];
    int saved_sp = caller->sp;
    Frame nf; memset(&nf, 0, sizeof(nf));
    if (frame_alloc_slots(&nf, m) != 0) return -1;
    nf.method = m; nf.clazz = &lc->cf; nf.owner = lc;
    nf.code = m->code; nf.code_len = m->code_len; nf.pc = 0;
    nf.sync_handle = -1; nf.caller_at = 0;
    const char *desc = cf_utf8(&lc->cf, m->desc_index);
    int is_static = (m->access_flags & ACC_STATIC) != 0;
    int slot = 0;
    if (!is_static) {
        if (nf.locals_cap > 0) nf.locals[slot] = v_ref(obj_h);
        slot = 1;
    }
    const char *p = desc ? desc + 1 : NULL;
    int ai = 0;
    while (p && *p && *p != ')') {
        const char *start = p;
        char t = *p;
        if (t == '[') { while (*p == '[') p++; }
        if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
        else if (*p) p++;
        (void)start;
        if (slot >= nf.locals_cap) break;
        Value av;
        if (ai < nargs) av = args[ai];
        else if (t == 'J') av = v_long(0);
        else if (t == 'D') av = v_double(0.0);
        else if (t == 'F') av = v_float(0.0f);
        else if (t == 'L' || t == '[') av = v_null();
        else av = v_int(0);
        if (t == 'L' || t == '[') {
            if (av.kind != VAL_REF && av.kind != VAL_NULL) av = v_null();
        } else if (t == 'J' && av.kind != VAL_LONG) {
            if (av.kind == VAL_INT) av = v_long(av.data);
            else av = v_long(0);
        } else if (t == 'D' && av.kind != VAL_DOUBLE) {
            if (av.kind == VAL_FLOAT) av = v_double(av.fdata);
            else if (av.kind == VAL_INT) av = v_double((double)av.data);
            else av = v_double(0);
        } else if (t == 'F' && av.kind != VAL_FLOAT) {
            if (av.kind == VAL_DOUBLE) av = v_float((float)av.ddata);
            else if (av.kind == VAL_INT) av = v_float((float)av.data);
            else av = v_float(0);
        } else if (t != 'J' && t != 'D' && t != 'F' && av.kind != VAL_INT) {
            av = v_int(0);
        }
        ai++;
        nf.locals[slot++] = av;
        if (t == 'J' || t == 'D') {
            if (slot < nf.locals_cap) nf.locals[slot++] = v_top();
        }
    }
    uint32_t saved_at = vm->cur_at;
    unsigned long seq0 = exc_dispatch_seq_get();
    vm->frames[vm->frame_count++] = nf;
    int ir = exec_loop(vm, base);
    vm->cur_at = saved_at;
    if (getenv("CSG_TRACE_ONREF") && (ir != 0 || vm->frame_count < base)) fprintf(stderr, "[x-method] %s fc=%d base=%d ir=%d\n", lc->name, vm->frame_count, base, ir);
    if (ir != 0) return ir;
    /* 异常已投递到调用者或更外层帧的处理器：目标帧已被弹出，不能按正常返回处理 */
    if (vm->frame_count < base) return 2;
    if (exc_dispatch_seq_get() != seq0) {
        int hidx = exc_last_handler_idx_get();
        if (hidx >= 0 && hidx < base) return 2;
    }
    char rt = desc_ret_type(desc);
    if (rt != 'V') {
        if (caller->sp > saved_sp) {
            Value rv = caller->stack[--caller->sp];
            if (ret_out) *ret_out = rv;
        } else if (ret_out) {
            memset(ret_out, 0, sizeof(*ret_out));
        }
    } else if (ret_out) {
        memset(ret_out, 0, sizeof(*ret_out));
    }
    caller->sp = saved_sp;
    return 0;
}

int make_string_arraylist(Vm *vm, const char **items, int n, int *out_h) {
    LoadedClass *alc = cl_load(vm->loader, "java/util/ArrayList");
    if (!alc) return -1;
    if (ensure_initialized(vm, alc) != 0) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = alc;
    if (init_instance_slots(vm, o, alc) != 0) return -1;
    const MethodInfo *ctor = cf_find_method(&alc->cf, "<init>", "()V");
    if (!ctor) return -1;
    Value rv;
    if (invoke_method_sync(vm, alc, ctor, h, NULL, 0, &rv) != 0) return -1;
    const MethodInfo *add = cf_find_method(&alc->cf, "add", "(Ljava/lang/Object;)Z");
    if (!add) return -1;
    for (int i = 0; i < n; i++) {
        int sh = string_alloc(vm, items[i], strlen(items[i]));
        if (sh < 0) return -1;
        Value arg = v_ref(sh);
        if (invoke_method_sync(vm, alc, add, h, &arg, 1, &rv) != 0) return -1;
    }
    *out_h = h;
    return 0;
}
const char *obj_string_field(Vm *vm, Obj *o, const char *clsname, const char *fld) {
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || !o->slots || !vm->loader) return NULL;
    LoadedClass *lc = cl_load(vm->loader, clsname);
    if (!lc) return NULL;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, lc, fld, &decl, &fi) != 0) {
        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[objfld] no field %s in %s\n", fld, clsname);
        return NULL;
    }
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[objfld] %s.%s decl=%s fi=%d base=%d idx=%d si=%d cap=%d\n", clsname, fld, decl?decl->name:"?", fi, instance_base(vm,decl), instance_slot_index(&decl->cf,fi), si, o->slot_count);
    if (si < 0 || si >= o->slot_count || !o->slots) return NULL;
    ClValue *sv = &o->slots[si];
    if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[objfld] svkind=%d\n", (int)sv->kind);
    if (sv->kind == VAL_REF) {
        Obj *field_obj = heap_get(vm, sv->data);
        if (field_obj && string_is_object(field_obj)) {
            Value vv; memset(&vv, 0, sizeof(vv)); vv.kind = VAL_REF; vv.data = sv->data;
            const char *res = value_as_string(vm, &vv);
            if (res && strcmp(res, "null") != 0) return res;
        }
    }
    return NULL;
}
static int heap_handle_of_obj(Vm *vm, const Obj *o) {
    if (!vm || !o) return -1;
    for (int b = 0; b < vm->heap_block_count; b++) {
        const Obj *base = vm->heap_blocks[b];
        if (base && o >= base && o < base + HEAP_BLOCK_SIZE)
            return b * HEAP_BLOCK_SIZE + (int)(o - base);
    }
    return -1;
}

Value obj_field_value_any(Vm *vm, Obj *o, const char *fld) {
    Value out; memset(&out, 0, sizeof(out)); out.kind = VAL_NULL;
    if (o && o->kind == OBJ_STRING) {
        int h = heap_handle_of_obj(vm, o);
        if (h >= 0 && string_materialize_real(vm, h) == 0) o = heap_get(vm, h);
    }
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || !o->slots || !vm->loader) return out;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, o->inst_class, fld, &decl, &fi) != 0) return out;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return out;
    return slot_to_value(&o->slots[si]);
}
static int make_boxed_instance(Vm *vm, const char *wrapper_cls, Value v, int *out_h) {
    LoadedClass *wc = cl_load(vm->loader, wrapper_cls);
    if (!wc) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = wc;
    if (init_instance_slots(vm, o, wc) != 0) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, wc, "value", &decl, &fi) != 0) return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return -1;
    value_to_slot(&o->slots[si], &v);
    *out_h = h;
    return 0;
}
int get_static_ref_field(Vm *vm, const char *cls, const char *fld, Value *out) {
    LoadedClass *lc = cl_load(vm->loader, cls);
    if (!lc) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, lc, fld, &decl, &fi) != 0 || !field_is_static(&decl->cf, fi)) return -1;
    if (ensure_initialized(vm, decl) != 0) return -1;
    if (!decl->statics) return -1;
    int ss = static_slot_index(&decl->cf, fi);
    if (ss < 0) return -1;
    ClValue *sv = &decl->statics[ss];
    if (sv->kind == VAL_REF) *out = v_ref(sv->data);
    else if (sv->kind == VAL_INT) *out = v_int(sv->data);
    else *out = v_null();
    return 0;
}
int make_path_obj(Vm *vm, const char *path) {
    int h = heap_alloc(vm, OBJ_PATH);
    if (h < 0) return -1;
    size_t n = strlen(path ? path : "");
    char *cp = (char *)malloc(n + 1);
    if (!cp) return -1;
    memcpy(cp, path ? path : "", n + 1);
    Obj *o = heap_at(vm, h);
    o->text = cp;
    o->text_owned = 1;
    return h;
}

Value obj_field_value_any(Vm *vm, Obj *o, const char *name);
/* 取 Path 参数的路径文本：兼容 VM 轻量 OBJ_PATH 与真实 sun.nio.fs.WindowsPath 实例
   （真实实例由 Paths.get / Path.of 的 JDK 字节码创建，路径被拆成 root + path 两个字段）。
   返回的指针指向 o->text / 字符串数据或内部静态缓冲，调用方应立即使用，勿长期持有。 */
const char *value_path_text(Vm *vm, const Value *v) {
    static char wp_buf[2048];
    if (!v || v->kind != VAL_REF) return NULL;
    Obj *o = heap_get(vm, v->data);
    if (!o) return NULL;
    if (o->kind == OBJ_PATH) return o->text ? o->text : "";
    if (string_is_object(o)) return o->text ? o->text : string_text_slow(vm, o);
    if (o->kind == OBJ_INSTANCE && o->inst_class && o->inst_class->name &&
        strcmp(o->inst_class->name, "sun/nio/fs/WindowsPath") == 0) {
        Value rv = obj_field_value_any(vm, o, "root");
        Value pv = obj_field_value_any(vm, o, "path");
        const char *rs = (rv.kind == VAL_REF) ? value_as_string(vm, &rv) : NULL;
        const char *ps = (pv.kind == VAL_REF) ? value_as_string(vm, &pv) : NULL;
        const char *use_p = ps ? ps : "";
        int abs_already = (use_p[0] && (use_p[1] == ':' || use_p[0] == '\\' || use_p[0] == '/' ||
                           (rs && rs[0] && strncmp(use_p, rs, strlen(rs)) == 0)));
        if (!abs_already && rs && rs[0])
            snprintf(wp_buf, sizeof(wp_buf), "%s%s", rs, use_p);
        else
            snprintf(wp_buf, sizeof(wp_buf), "%s", use_p);
        if (getenv("CSG_DEBUG_PATH"))
            fprintf(stderr, "[path] inst=%s rv.kind=%d pv.kind=%d rs=[%s] ps=[%s] -> [%s]\n",
                    o->inst_class->name, (int)rv.kind, (int)pv.kind, rs ? rs : "(null)", ps ? ps : "(null)", wp_buf);
        return wp_buf;
    }
    return value_as_string(vm, v);
}

int make_file_instance(Vm *vm, const char *path, int *out_h) {
    LoadedClass *lc = cl_load(vm->loader, "java/io/File");
    if (!lc) return -1;
    if (ensure_initialized(vm, lc) != 0) return -1;
    const MethodInfo *ctor = cf_find_method(&lc->cf, "<init>", "(Ljava/lang/String;)V");
    if (!ctor) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h); o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    int sh = string_alloc(vm, path, strlen(path));
    if (sh < 0) return -1;
    Value arg = v_ref(sh), rv;
    if (invoke_method_sync(vm, lc, ctor, h, &arg, 1, &rv) != 0) return -1;
    *out_h = h; return 0;
}
int make_enum_constant_by_name(Vm *vm, const char *tn, const char *want, Value *out) {
    int ah = make_enum_constants_array(vm, tn);
    if (ah < 0) return -1;
    Obj *ao = heap_get(vm, ah);
    if (!ao || ao->kind != OBJ_REF_ARRAY) return -1;
    for (int i = 0; i < ao->length; i++) {
        Obj *eo = heap_get(vm, ao->refs[i]);
        if (!eo || eo->kind != OBJ_INSTANCE) continue;
        Value nv = obj_field_value_any(vm, eo, "name");
        const char *en = (nv.kind == VAL_REF) ? value_as_string(vm, &nv) : NULL;
        if (en && strcmp(en, want) == 0) { *out = v_ref(ao->refs[i]); return 0; }
    }
    return -1;
}
LoadedClass *find_concrete_method(Vm *vm, LoadedClass *lc, const char *name, const char *desc, const MethodInfo **out) {
    for (LoadedClass *c = lc; c; ) {
        for (uint16_t i = 0; i < c->cf.methods_count; i++) {
            const MethodInfo *m = &c->cf.methods[i];
            const char *mn = cf_utf8(&c->cf, m->name_index);
            if (!mn || mn[0] != name[0] || !csg_streq(mn + 1, name + 1)) continue;
            const char *md = cf_utf8(&c->cf, m->desc_index);
            if (md && csg_streq(md, desc) && m->code) {
                *out = m; return c;
            }
        }
        if (!c->cf.super_class) break;
        const char *sup = cp_class_utf8(&c->cf, c->cf.super_class);
        if (!sup || !vm->loader) break;
        LoadedClass *pc = cl_load(vm->loader, sup);
        if (!pc || pc == c) break;
        c = pc;
    }
    return NULL;
}
int make_instance_noarg(Vm *vm, const char *cls, int *out_h) {
    LoadedClass *lc = cl_load(vm->loader, cls);
    if (!lc) return -1;
    if (ensure_initialized(vm, lc) != 0) return -1;
    const MethodInfo *ctor = NULL;
    LoadedClass *decl = find_concrete_method(vm, lc, "<init>", "()V", &ctor);
    if (!decl || !ctor) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    if (invoke_method_sync(vm, decl, ctor, h, NULL, 0, NULL) != 0) return -1;
    *out_h = h;
    return 0;
}

/* 轻量 ServiceLoader：按 META-INF/services/<接口全限定名> 读取 classpath 中的提供者。
   refs 保存提供者类名字符串句柄，native_aux 作为迭代游标；iterator() 返回共享 refs 的新游标对象。 */
int make_service_loader(Vm *vm, const char *iface_name, int *out_h) {
    if (!vm || !vm->classpath || !iface_name) return -1;
    char res[512];
    size_t rn = (size_t)snprintf(res, sizeof(res), "META-INF/services/");
    for (const char *p = iface_name; *p && rn + 1 < sizeof(res); p++)
        res[rn++] = (*p == '/') ? '.' : *p;
    res[rn] = 0;
    uint8_t **outs = NULL; size_t *lens = NULL; int rcount = 0;
    int cap = 0, n = 0; int32_t *prov = NULL;
    if (cp_read_resources(vm->classpath, res, &outs, &lens, &rcount) == 0) {
        for (int i = 0; i < rcount; i++) {
            const char *s = (const char *)outs[i];
            size_t len = lens[i];
            size_t pos = 0;
            while (pos < len) {
                size_t e = pos;
                while (e < len && s[e] != '\n' && s[e] != '\r') e++;
                size_t a = pos, b = e;
                while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
                size_t cut = len;
                for (size_t k = a; k < b; k++) if (s[k] == '#') { cut = k; break; }
                b = cut < b ? cut : b;
                while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
                if (b > a) {
                    char cls[512]; size_t cn = 0;
                    for (size_t k = a; k < b && cn + 1 < sizeof(cls); k++)
                        cls[cn++] = (s[k] == '.') ? '/' : s[k];
                    cls[cn] = 0;
                    /* DriverManager 会通过 ServiceLoader 预加载全部 JDBC 驱动；CSG VM 目前无法承受 Oracle 等驱动的
                       JMX/安全静态初始化，按当前默认数据源启动路径只保留 MySQL 与 CSDB 驱动。 */
                    if (strcmp(iface_name, "java/sql/Driver") == 0 &&
                        strcmp(cls, "com/mysql/cj/jdbc/Driver") != 0 &&
                        strcmp(cls, "edu/csdb/jdbc/CsdbDriver") != 0) {
                        pos = e + 1;
                        continue;
                    }
                    if (cls[0]) {
                        int sh = string_alloc(vm, cls, cn);
                        if (sh < 0) return -1;
                        if (n >= cap) {
                            int ncap = cap ? cap * 2 : 4;
                            int32_t *np = (int32_t *)realloc(prov, (size_t)ncap * sizeof(int32_t));
                            if (!np) return -1;
                            prov = np; cap = ncap;
                        }
                        prov[n++] = sh;
                    }
                }
                pos = e + 1;
            }
            free(outs[i]);
        }
        free(outs); free(lens);
    }
    int h = heap_alloc(vm, OBJ_SERVICE_LOADER);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->length = n;
    o->refs = prov;
    o->native_aux = 0;
    o->elem_cls = vm_dup_str(iface_name);
    *out_h = h;
    return 0;
}

int service_loader_try_invoke(Vm *vm, Frame *f, Obj *lo, const char *name, int argc) {
    if (!lo || lo->kind != OBJ_SERVICE_LOADER) return 0;
    if (strcmp(name, "iterator") == 0 && argc == 0) {
        int h = heap_alloc(vm, OBJ_SERVICE_LOADER);
        if (h < 0) return -1;
        Obj *o = heap_at(vm, h);
        o->length = lo->length;
        o->refs = lo->refs;
        o->native_aux = 0;
        o->elem_cls = lo->elem_cls;
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(h);
        return 1;
    }
    if (strcmp(name, "hasNext") == 0 && argc == 0) {
        int has = (lo->native_aux < lo->length);
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(has);
        return 1;
    }
    if (strcmp(name, "next") == 0 && argc == 0) {
        if (lo->native_aux >= lo->length) {
            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/util/NoSuchElementException"), vm->cur_at) != 0) return -1;
            return 1;
        }
        int32_t sh = (lo->refs && lo->refs[lo->native_aux] >= 0) ? lo->refs[lo->native_aux] : -1;
        lo->native_aux++;
        Obj *so = sh >= 0 ? heap_get(vm, sh) : NULL;
        const char *cname = (so && so->text) ? so->text : NULL;
        if (!cname) return -1;
        int ih = -1;
        if (make_instance_noarg(vm, cname, &ih) != 0) return -1;
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ih);
        return 1;
    }
    return 0;
}

int try_bind_string_convert(Vm *vm, Value val, Value rt, Value *out_val) {
    if (val.kind != VAL_REF || rt.kind != VAL_REF) return 0;
    Obj *val_obj = heap_get(vm, val.data);
    if (!val_obj || !string_is_object(val_obj)) return 0;
    const char *str = value_as_string(vm, &val);
    if (!str) return 0;
    Obj *rto = heap_get(vm, rt.data);
    if (!rto || rto->kind != OBJ_INSTANCE) return 0;
    Value rv = obj_field_value_any(vm, rto, "resolved");
    if (rv.kind != VAL_REF) rv = obj_field_value_any(vm, rto, "type");
    if (rv.kind != VAL_REF) { if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] no type field\n"); return 0; }
    Obj *co = heap_get(vm, rv.data);
    if (!co || co->kind != OBJ_CLASS || !co->text) { if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] not class kind=%d text=%s\n", co?co->kind:-1, (co&&co->text)?co->text:"?"); return 0; }
    const char *tn = co->text;
    if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] str=%s target=%s\n", str, tn);
    if (strcmp(tn, "java/lang/String") == 0) { *out_val = val; return 1; }
    const char *wrapper = NULL; int kind = 0; /* 1=int 2=long 3=double 4=boolean 5=char */
    if (strcmp(tn, "int") == 0 || strcmp(tn, "java/lang/Integer") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "long") == 0 || strcmp(tn, "java/lang/Long") == 0) { wrapper = "java/lang/Long"; kind = 2; }
    else if (strcmp(tn, "double") == 0 || strcmp(tn, "java/lang/Double") == 0) { wrapper = "java/lang/Double"; kind = 3; }
    else if (strcmp(tn, "float") == 0 || strcmp(tn, "java/lang/Float") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "short") == 0 || strcmp(tn, "java/lang/Short") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "byte") == 0 || strcmp(tn, "java/lang/Byte") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "boolean") == 0 || strcmp(tn, "java/lang/Boolean") == 0) { wrapper = "java/lang/Boolean"; kind = 4; }
    else if (strcmp(tn, "char") == 0 || strcmp(tn, "java/lang/Character") == 0) { wrapper = "java/lang/Character"; kind = 5; }
    if (wrapper) {
        Value bv; memset(&bv, 0, sizeof(bv));
        if (kind == 1) { long x = strtol(str, NULL, 10); bv = v_int((int32_t)x); }
        else if (kind == 2) { long long x = strtoll(str, NULL, 10); bv.kind = VAL_LONG; bv.ldata = x; }
        else if (kind == 3) { bv = v_double(strtod(str, NULL)); }
        else if (kind == 4) { bv = v_int((strcmp(str, "true") == 0 || strcmp(str, "TRUE") == 0) ? 1 : 0); }
        else if (kind == 5) { bv = v_int(str[0] ? (unsigned char)str[0] : 0); }
        int bh = -1;
        if (make_boxed_instance(vm, wrapper, bv, &bh) != 0) return 0;
        *out_val = v_ref(bh);
        return 1;
    }
    /* enum */
    LoadedClass *ec = cl_load(vm->loader, tn);
    if (ec && (ec->cf.access_flags & ACC_ENUM)) {
        int ah = make_enum_constants_array(vm, tn);
        if (ah < 0) return 0;
        Obj *ao = heap_get(vm, ah);
        for (int i = 0; i < ao->length; i++) {
            Obj *eo = heap_get(vm, ao->refs[i]);
            if (!eo || eo->kind != OBJ_INSTANCE) continue;
            Value nv = obj_field_value_any(vm, eo, "name");
            const char *en = (nv.kind == VAL_REF) ? value_as_string(vm, &nv) : NULL;
            if (en) { int eq = 1; for (const char *a = en, *b = str; *a || *b; a++, b++) { char ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a; char cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b; if (ca != cb) { eq = 0; break; } } if (eq) { *out_val = v_ref(ao->refs[i]); return 1; } }
        }
    }
    return 0;
}
static void ann_val_from_object(Vm *vm, Value v, char rt, AnnVal *av) {
    memset(av, 0, sizeof(*av)); av->tag = (uint8_t)rt; av->ref = -1;
    if (rt == 'Z' || rt == 'B' || rt == 'C' || rt == 'S' || rt == 'I' || rt == 'J' ||
        rt == 'F' || rt == 'D') {
        if (v.kind == VAL_INT) { av->iv = v.data; av->dv = (double)v.data; }
        else if (v.kind == VAL_LONG) { av->iv = v.ldata; av->dv = (double)v.ldata; }
        else if (v.kind == VAL_FLOAT) { av->dv = v.fdata; av->iv = (int64_t)v.fdata; }
        else if (v.kind == VAL_DOUBLE) { av->dv = v.ddata; av->iv = (int64_t)v.ddata; }
        else if (v.kind == VAL_REF) {
            Obj *o = heap_get(vm, v.data);
            if (o && o->kind == OBJ_INSTANCE) {
                Value mv = obj_field_value_any(vm, o, "value");
                if (mv.kind == VAL_INT) { av->iv = mv.data; av->dv = (double)mv.data; }
                else if (mv.kind == VAL_LONG) { av->iv = mv.ldata; av->dv = (double)mv.ldata; }
                else if (mv.kind == VAL_FLOAT) { av->dv = mv.fdata; av->iv = (int64_t)mv.fdata; }
                else if (mv.kind == VAL_DOUBLE) { av->dv = mv.ddata; av->iv = (int64_t)mv.ddata; }
                else if (mv.kind == VAL_REF) { av->ref = mv.data; }
            }
        }
        return;
    }
    if (rt == 'L' || rt == '[') {
        av->ref = (v.kind == VAL_REF) ? v.data : -1;
        if (v.kind == VAL_REF) {
            Obj *o = heap_get(vm, v.data);
            if (o && o->kind == OBJ_INSTANCE && !o->inst_class) av->ref = -1;
        }
    }
}
int make_synthesized_annotation(Vm *vm, Value handler_v, int *out_h) {
    if (handler_v.kind != VAL_REF) return 1;
    Obj *ho = heap_get(vm, handler_v.data);
    if (!ho || ho->kind != OBJ_INSTANCE || !ho->inst_class || !ho->inst_class->name) return 1;
    if (strcmp(ho->inst_class->name, "org/springframework/core/annotation/SynthesizedMergedAnnotationInvocationHandler") != 0)
        return 1;
    Value anv = obj_field_value_any(vm, ho, "annotation");
    Value tv = obj_field_value_any(vm, ho, "type");
    if (anv.kind != VAL_REF || tv.kind != VAL_REF) return 1;
    Obj *ano = heap_get(vm, anv.data);
    Obj *tvo = heap_get(vm, tv.data);
    if (!ano || ano->kind != OBJ_INSTANCE || !tvo || tvo->kind != OBJ_CLASS || !tvo->text) return 1;
    char ancls[512]; size_t k = 0;
    for (size_t i = 0; tvo->text[i] && k + 1 < sizeof(ancls); i++)
        ancls[k++] = tvo->text[i] == '.' ? '/' : tvo->text[i];
    ancls[k] = 0;
    LoadedClass *alc = cl_load(vm->loader, ancls);
    if (!alc) return -1;
    const MethodInfo *am = NULL;
    LoadedClass *decl = find_concrete_method(vm, ano->inst_class, "getAttributeValue",
        "(Ljava/lang/String;Ljava/lang/Class;)Ljava/lang/Object;", &am);
    if (!decl || !am) { fprintf(stderr, "[synth] no getAttributeValue on %s\n", ano->inst_class->name); return -1; }
    int ah = heap_alloc(vm, OBJ_ANNOTATION);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->elem_cls = vm_dup_str(ancls);
    ao->text = ao->elem_cls;
    int cap = alc->cf.methods_count > 0 ? alc->cf.methods_count : 1;
    ObjAnno *an = calloc(1, sizeof(*an));
    if (!an) return -1;
    ao->anno = an;
    an->keys = calloc((size_t)cap, sizeof(char *));
    an->tags = calloc((size_t)cap, sizeof(uint8_t));
    an->refs = calloc((size_t)cap, sizeof(int32_t));
    an->ints = calloc((size_t)cap, sizeof(int64_t));
    an->dbls = calloc((size_t)cap, sizeof(double));
    int n = 0;
    for (uint16_t mi = 0; mi < alc->cf.methods_count; mi++) {
        const MethodInfo *m = &alc->cf.methods[mi];
        const char *mn = cf_utf8(&alc->cf, m->name_index);
        const char *md = cf_utf8(&alc->cf, m->desc_index);
        if (!mn || !md || mn[0] == '<' || md[0] != '(') continue;
        if (strchr(md, ')') == NULL || strchr(md, ')')[1] == 0) continue;
        if ((m->access_flags & 0x0008) != 0) continue; /* static */
        const char *rd = strchr(md, ')') + 1;
        char cb[600];
        if (desc_to_class_name(rd, cb, sizeof(cb)) != 0) continue;
        if (rd[0] == 'Z') strcpy(cb, "java/lang/Boolean");
        else if (rd[0] == 'B') strcpy(cb, "java/lang/Byte");
        else if (rd[0] == 'C') strcpy(cb, "java/lang/Character");
        else if (rd[0] == 'S') strcpy(cb, "java/lang/Short");
        else if (rd[0] == 'I') strcpy(cb, "java/lang/Integer");
        else if (rd[0] == 'J') strcpy(cb, "java/lang/Long");
        else if (rd[0] == 'F') strcpy(cb, "java/lang/Float");
        else if (rd[0] == 'D') strcpy(cb, "java/lang/Double");
        int ch = intern_class_obj(vm, cb);
        if (ch < 0) return -1;
        int nh = string_alloc(vm, mn, strlen(mn));
        if (nh < 0) return -1;
        Value aargs[2]; aargs[0] = v_ref(nh); aargs[1] = v_ref(ch);
        Value rv; memset(&rv, 0, sizeof(rv));
        if (invoke_method_sync(vm, decl, am, anv.data, aargs, 2, &rv) != 0) {
            fprintf(stderr, "[synth] attr call failed %s.%s desc=%s\n", ancls, mn, rd);
            return -1;
        }
        AnnVal av;
        ann_val_from_object(vm, rv, rd[0], &av);
        ao->anno->keys[n] = vm_dup_str(mn);
        ao->anno->tags[n] = av.tag;
        ao->anno->refs[n] = av.ref;
        ao->anno->ints[n] = av.iv;
        ao->anno->dbls[n] = av.dv;
        n++;
    }
    ao->anno->n = n;
    *out_h = ah;
    return 0;
}
static void map_put_java(Vm *vm, int map_h, int key_h, int val_h) {
    LoadedClass *hm = cl_load(vm->loader, "java/util/HashMap");
    if (!hm) return;
    if (ensure_initialized(vm, hm) != 0) return;
    const MethodInfo *pm = cf_find_method(&hm->cf, "put",
        "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    if (!pm) return;
    Value a[2]; a[0] = v_ref(key_h); a[1] = v_ref(val_h); Value rv;
    invoke_method_sync(vm, hm, pm, map_h, a, 2, &rv);
}
static int map_get_java(Vm *vm, int map_h, int key_h) {
    LoadedClass *hm = cl_load(vm->loader, "java/util/HashMap");
    if (!hm) return -1;
    if (ensure_initialized(vm, hm) != 0) return -1;
    const MethodInfo *gm = cf_find_method(&hm->cf, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
    if (!gm) return -1;
    Value a[1]; a[0] = v_ref(key_h); Value rv; memset(&rv, 0, sizeof(rv));
    if (invoke_method_sync(vm, hm, gm, map_h, a, 1, &rv) != 0) return -1;
    return (rv.kind == VAL_REF && rv.data >= 0) ? rv.data : -1;
}
static void list_addall_java(Vm *vm, int list_h, int add_h) {
    LoadedClass *al = cl_load(vm->loader, "java/util/ArrayList");
    if (!al) return;
    if (ensure_initialized(vm, al) != 0) return;
    const MethodInfo *am = cf_find_method(&al->cf, "addAll", "(Ljava/util/Collection;)Z");
    if (!am) return;
    Value a[1]; a[0] = v_ref(add_h); Value rv;
    invoke_method_sync(vm, al, am, list_h, a, 1, &rv);
}
static int make_simple_hashmap(Vm *vm, int *out_h) {
    LoadedClass *hm = cl_load(vm->loader, "java/util/HashMap");
    if (!hm) return -1;
    if (ensure_initialized(vm, hm) != 0) return -1;
    const MethodInfo *ci = cf_find_method(&hm->cf, "<init>", "()V");
    if (!ci) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h); o->inst_class = hm;
    if (init_instance_slots(vm, o, hm) != 0) return -1;
    if (invoke_method_sync(vm, hm, ci, h, NULL, 0, NULL) != 0) return -1;
    *out_h = h; return 0;
}
static int make_string_arraylist_from_array(Vm *vm, char **items, int n, int *out_h) {
    const char *tmp[64];
    if (n > 64) n = 64;
    for (int i = 0; i < n; i++) tmp[i] = items[i];
    return make_string_arraylist(vm, tmp, n, out_h);
}
static int parse_factories_text(Vm *vm, int mh, const char *text, size_t len) {
    const char *p = text;
    const char *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (ll > 0 && p[ll - 1] == '\r') ll--;
        char line[2048];
        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = 0;
        p = nl ? nl + 1 : end;
        char logical[8192]; logical[0] = 0;
        /* 每行独立解析；反斜杠续行兼容放在块内循环外先处理单行。 */
        size_t l0 = strlen(line);
        int cont = 0;
        if (l0 > 0 && line[l0 - 1] == '\\') { cont = 1; line[--l0] = 0; }
        size_t cl = strlen(logical);
        if (cl + l0 + 1 < sizeof(logical)) snprintf(logical + cl, sizeof(logical) - cl, "%s", line);
        if (cont) {
            /* 罕见续行：把当前行拼到 logical 并继续收集，直到非续行。 */
            while (cont && p < end) {
                const char *nl2 = memchr(p, '\n', (size_t)(end - p));
                size_t l2 = nl2 ? (size_t)(nl2 - p) : (size_t)(end - p);
                if (l2 > 0 && p[l2 - 1] == '\r') l2--;
                char line2[2048];
                if (l2 >= sizeof(line2)) l2 = sizeof(line2) - 1;
                memcpy(line2, p, l2); line2[l2] = 0;
                p = nl2 ? nl2 + 1 : end;
                size_t l2s = strlen(line2);
                cont = 0;
                if (l2s > 0 && line2[l2s - 1] == '\\') { cont = 1; line2[--l2s] = 0; }
                cl = strlen(logical);
                if (cl + l2s + 1 < sizeof(logical)) snprintf(logical + cl, sizeof(logical) - cl, "%s", line2);
            }
        }
        char *ls = logical;
        while (*ls == ' ' || *ls == '\t') ls++;
        if (*ls && *ls != '#' && *ls != '!') {
            char *eq = strchr(ls, '='); if (!eq) eq = strchr(ls, ':');
            if (eq) {
                char *ke = eq; while (ke > ls && (ke[-1] == ' ' || ke[-1] == '\t')) ke--; *ke = 0;
                char *vv = eq + 1; while (*vv == ' ' || *vv == '\t') vv++;
                char *vals[64]; int nv = 0;
                char *save = vv;
                while (save && *save && nv < 64) {
                    char *comma = strchr(save, ',');
                    if (comma) *comma = 0;
                    char *vs = save; while (*vs == ' ' || *vs == '\t') vs++;
                    char *ve = vs + strlen(vs); while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
                    if (*vs) {
                        /* CSG VM 的 Logback/JORAN 文本节点支持尚不完整：跳过 Boot 对 logback-spring.xml 的重配置，
                           沿用 CSG 现有的 SLF4J/Logback 默认初始化路径。 */
                        if (strcmp(vs, "org.springframework.boot.context.logging.LoggingApplicationListener") == 0) {
                            save = comma ? comma + 1 : NULL;
                            continue;
                        }
                        vals[nv++] = vs;
                    }
                    save = comma ? comma + 1 : NULL;
                }
                if (nv > 0) {
                    int lh = -1;
                    if (make_string_arraylist_from_array(vm, vals, nv, &lh) != 0) return -1;
                    int kh = string_alloc(vm, ls, strlen(ls));
                    if (kh < 0) return -1;
                    int exist = map_get_java(vm, mh, kh);
                    if (exist >= 0) list_addall_java(vm, exist, lh);
                    else map_put_java(vm, mh, kh, lh);
                }
            }
        }
    }
    return 0;
}

int make_factories_map(Vm *vm, const char *resource, int *out_h) {
    if (!vm || !vm->classpath) return -1;
    int mh = -1;
    if (make_simple_hashmap(vm, &mh) != 0) return -1;
    uint8_t **outs = NULL; size_t *lens = NULL; int rcount = 0;
    if (cp_read_resources(vm->classpath, resource, &outs, &lens, &rcount) == 0) {
        for (int i = 0; i < rcount; i++) {
            if (parse_factories_text(vm, mh, (const char *)outs[i], lens[i]) != 0) {
                for (int k = 0; k < rcount; k++) free(outs[k]);
                free(outs); free(lens);
                return -1;
            }
        }
        for (int i = 0; i < rcount; i++) free(outs[i]);
        free(outs); free(lens);
    }
    *out_h = mh;
    return 0;
}
int read_classpath_file(Vm *vm, const char *path, uint8_t **out, size_t *out_len) {
    if (!vm || !path || !vm->classpath) return -1;
    const char *pp = path;
    while (*pp == '/') pp++;
    char rel[1024]; size_t rl = 0;
    while (*pp && rl + 1 < sizeof(rel)) rel[rl++] = *pp++;
    rel[rl] = 0;
    char cpbuf[4096]; snprintf(cpbuf, sizeof(cpbuf), "%s", vm->classpath);
    char *cur = cpbuf;
    while (cur && *cur) {
        char *sep = strchr(cur, ';'); if (sep) *sep = 0;
        char *ent = cur; cur = sep ? sep + 1 : NULL;
        if (!ent[0] || strstr(ent, ".jar")) continue;
        char fp[1536]; snprintf(fp, sizeof(fp), "%s/%s", ent, rel);
        FILE *fpfile = fopen(fp, "rb");
        if (!fpfile) continue;
        fseek(fpfile, 0, SEEK_END); long sz = ftell(fpfile); fseek(fpfile, 0, SEEK_SET);
        if (sz < 0) { fclose(fpfile); continue; }
        uint8_t *buf = malloc((size_t)sz + 1);
        if (!buf) { fclose(fpfile); return -1; }
        size_t rd = fread(buf, 1, (size_t)sz, fpfile);
        fclose(fpfile);
        *out = buf; *out_len = rd;
        return 0;
    }
    if (cp_read_resource(vm->classpath, rel, out, out_len) == 0) return 0;
    return -1;
}
int classpath_file_exists(Vm *vm, const char *path) {
    uint8_t *buf = NULL; size_t len = 0;
    if (read_classpath_file(vm, path, &buf, &len) == 0) { free(buf); return 1; }
    return 0;
}
static int str_ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}
static int scan_name_is_class(const char *n) {
    size_t len = 0;
    while (n[len]) len++;
    if (len <= 6) return 0;
    return n[len - 6] == '.' && n[len - 5] == 'c' && n[len - 4] == 'l' &&
           n[len - 3] == 'a' && n[len - 2] == 's' && n[len - 1] == 's';
}

static void scan_class_files(const char *full_dir, const char *rel_dir, char ***out, int *nout) {
#if defined(_WIN32) || defined(__CYGWIN__)
    /* 直接走 Win32 FindFirstFileEx：一次系统调用拿齐目录项与属性，避免 Cygwin
       opendir/readdir + 每个条目一次 stat 的 POSIX 封装开销。 */
    char pat[1600];
    int pn = snprintf(pat, sizeof(pat), "%s\\*", full_dir);
    if (pn <= 0 || (size_t)pn >= sizeof(pat)) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileExA(pat, FindExInfoBasic, &fd, FindExSearchNameMatch,
                                NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const char *nm = fd.cFileName;
        if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
        char fp[1536], rp[1536];
        snprintf(fp, sizeof(fp), "%s/%s", full_dir, nm);
        if (rel_dir && rel_dir[0]) snprintf(rp, sizeof(rp), "%s/%s", rel_dir, nm);
        else snprintf(rp, sizeof(rp), "%s", nm);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            scan_class_files(fp, rp, out, nout);
        } else if (scan_name_is_class(nm)) {
            char **tmp = realloc(*out, (size_t)(*nout + 1) * sizeof(char *));
            if (!tmp) continue;
            *out = tmp;
            size_t rl = strlen(rp) + 1;
            char *cp = malloc(rl);
            if (cp) { memcpy(cp, rp, rl); (*out)[*nout] = cp; (*nout)++; }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(full_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char fp[1536], rp[1536];
        snprintf(fp, sizeof(fp), "%s/%s", full_dir, e->d_name);
        if (rel_dir && rel_dir[0]) snprintf(rp, sizeof(rp), "%s/%s", rel_dir, e->d_name);
        else snprintf(rp, sizeof(rp), "%s", e->d_name);
        struct stat st;
        if (stat(fp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scan_class_files(fp, rp, out, nout);
        } else if (scan_name_is_class(e->d_name)) {
            char **tmp = realloc(*out, (size_t)(*nout + 1) * sizeof(char *));
            if (!tmp) continue;
            *out = tmp;
            size_t rl = strlen(rp) + 1;
            char *cp = malloc(rl);
            if (cp) { memcpy(cp, rp, rl); (*out)[*nout] = cp; (*nout)++; }
        }
    }
    closedir(d);
#endif
}
int make_classpath_resources(Vm *vm, const char *pattern, int *out_h) {
    const char *original = pattern ? pattern : "";
    const char *p = original;
    int all_matching_roots = 0;
    if (strncmp(p, "classpath*:", 11) == 0) {
        all_matching_roots = 1;
        p += 11;
    } else if (strncmp(p, "classpath:", 10) == 0) {
        p += 10;
    }
    while (*p == '/') p++;

    /* 精确资源（无 Ant 通配符）必须保留 Spring 的惰性资源语义：
     * classpath: 即使资源不存在也返回一个 ClassPathResource，由后续 getInputStream/exists 决定；
     * classpath*: 则聚合所有 classpath 根中的同名资源。旧实现只扫描 .class，
     * 会让 @PropertySource("*.yml") 等非类资源解析为空并被静默跳过。 */
    if (!strpbrk(p, "*?")) {
        int *roots = NULL;
        int root_count = 0;
        int found = (p[0] && cp_find_resource_roots(vm->classpath, p, &roots, &root_count) == 0)
                        ? root_count : 0;
        if (!all_matching_roots) {
            if (found > 1) found = 1;
            if (found == 0) found = 1; /* 惰性不存在资源 */
        }
        LoadedClass *cplc = cl_load(vm->loader, "org/springframework/core/io/ClassPathResource");
        const MethodInfo *ctor = cplc ? cf_find_method(&cplc->cf, "<init>",
                                                       "(Ljava/lang/String;)V") : NULL;
        int ah = ctor ? heap_alloc(vm, OBJ_REF_ARRAY) : -1;
        if (ah >= 0) {
            Obj *ao = heap_at(vm, ah);
            ao->length = found;
            ao->elem_kind = OBJ_INSTANCE;
            ao->elem_cls = vm_dup_str("org/springframework/core/io/Resource");
            ao->refs = malloc((size_t)(found > 0 ? found : 1) * sizeof(int32_t));
            if (!ao->refs) {
                free(roots);
                return -1;
            }
            int made = 0;
            for (int i = 0; i < found; i++) {
                int sh = string_alloc(vm, p, strlen(p));
                int rh = heap_alloc(vm, OBJ_INSTANCE);
                if (sh < 0 || rh < 0) break;
                Obj *ro = heap_at(vm, rh);
                ro->inst_class = cplc;
                if (init_instance_slots(vm, ro, cplc) != 0) break;
                Value arg = v_ref(sh), rv;
                if (invoke_method_sync(vm, cplc, ctor, rh, &arg, 1, &rv) != 0) break;
                ao->refs[made++] = rh;
            }
            ao->length = made;
            free(roots);
            if (made == found || (!all_matching_roots && made == 1)) {
                *out_h = ah;
                return 0;
            }
        }
        free(roots);
        /* 构造失败时继续走旧扫描路径，避免改变类扫描兜底行为。 */
    }

    char base[768]; size_t bi = 0;
    for (const char *q = p; *q && *q != '*' && bi + 1 < sizeof(base); q++) {
        base[bi++] = *q == '\\' ? '/' : *q;
    }
    while (bi > 0 && base[bi - 1] == '/') bi--;
    base[bi] = 0;
    char **files = NULL; int n = 0;
    if (vm->classpath && vm->classpath[0]) {
        char cpbuf[4096];
        snprintf(cpbuf, sizeof(cpbuf), "%s", vm->classpath);
        char *cur = cpbuf;
        while (cur && *cur) {
            char *sep = strchr(cur, ';');
            if (sep) *sep = 0;
            char *ent = cur;
            cur = sep ? sep + 1 : NULL;
            if (!ent[0] || str_ends_with(ent, ".jar") || strstr(ent, ".jar")) continue;
            char full[1536];
            if (base[0]) snprintf(full, sizeof(full), "%s/%s", ent, base);
            else snprintf(full, sizeof(full), "%s", ent);
            if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[scan-res] pattern=%s root=%s\n", p, full);
            scan_class_files(full, base, &files, &n);
        }
        if (base[0]) {
            char jpref[800];
            snprintf(jpref, sizeof(jpref), "%s/", base);
            char **jfiles = NULL; int jn = 0;
            cp_list_archive_resources(vm->classpath, jpref, ".class", &jfiles, &jn);
            for (int ji = 0; ji < jn; ji++) {
                char **tmp = realloc(files, (size_t)(n + 1) * sizeof(char *));
                if (!tmp) { free(jfiles[ji]); continue; }
                files = tmp;
                files[n++] = jfiles[ji];
            }
            free(jfiles);
        }
    }
    if (getenv("CSG_DEBUG_SCAN")) {
        fprintf(stderr, "[scan-pattern] %s -> n=%d", pattern ? pattern : "?", n);
        for (int _i = 0; _i < n && _i < 12; _i++) fprintf(stderr, " %s", files[_i]);
        fprintf(stderr, "\n");
    }
    LoadedClass *cplc = cl_load(vm->loader, "org/springframework/core/io/ClassPathResource");
    if (!cplc) return -1;
    const MethodInfo *ctor = cf_find_method(&cplc->cf, "<init>", "(Ljava/lang/String;)V");
    if (!ctor) { fprintf(stderr, "[scan-res] no ClassPathResource(String) ctor\n"); return -1; }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("org/springframework/core/io/Resource");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    for (int i = 0; i < n; i++) {
        int sh = string_alloc(vm, files[i], strlen(files[i]));
        int rh = heap_alloc(vm, OBJ_INSTANCE);
        if (sh < 0 || rh < 0) return -1;
        Obj *ro = heap_at(vm, rh);
        ro->inst_class = cplc;
        if (init_instance_slots(vm, ro, cplc) != 0) return -1;
        Value arg = v_ref(sh), rv;
        if (invoke_method_sync(vm, cplc, ctor, rh, &arg, 1, &rv) != 0) return -1;
        ao->refs[i] = rh;
        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[scan-res] file=%s h=%d\n", files[i], rh);
        free(files[i]);
    }
    free(files);
    *out_h = ah;
    return 0;
}
int make_byte_array_input_stream(Vm *vm, const uint8_t *data, size_t len) {
    int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = (int32_t)len;
    ao->ints = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
    if (!ao->ints) return -1;
    for (size_t i = 0; i < len; i++) ao->ints[i] = data[i];
    LoadedClass *blc = cl_load(vm->loader, "java/io/ByteArrayInputStream");
    if (!blc) return -1;
    if (ensure_initialized(vm, blc) != 0) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = blc;
    if (init_instance_slots(vm, o, blc) != 0) return -1;
    const MethodInfo *ctor = cf_find_method(&blc->cf, "<init>", "([B)V");
    if (!ctor) return -1;
    Value arg = v_ref(ah), rv;
    if (invoke_method_sync(vm, blc, ctor, h, &arg, 1, &rv) != 0) return -1;
    return h;
}

/* ===== Files.newDirectoryStream 的轻量目录流（OBJ_DIR_STREAM） =====
   简易 glob 匹配：* 任意序列、? 单字符、{a,b,c} 花括号分支（可嵌套）。 */
static int csgv_glob_match_simple(const char *pat, const char *s) {
    const char *p = pat, *q = s, *star = NULL, *ss = NULL;
    while (*q) {
        if (*p == '?' || *p == *q) { p++; q++; }
        else if (*p == '*') { star = p++; ss = q; }
        else if (star) { p = star + 1; q = ++ss; }
        else return 0;
    }
    while (*p == '*') p++;
    return *p == 0;
}
static int csgv_glob_match(const char *pat, const char *s) {
    const char *lb = strchr(pat, '{');
    if (!lb) return csgv_glob_match_simple(pat, s);
    int depth = 0; const char *rb = NULL;
    for (const char *p = lb; *p; p++) {
        if (*p == '{') depth++;
        else if (*p == '}') { depth--; if (depth == 0) { rb = p; break; } }
    }
    if (!rb) return csgv_glob_match_simple(pat, s);
    size_t pre_len = (size_t)(lb - pat);
    const char *suf = rb + 1;
    const char *p = lb + 1;
    while (p <= rb) {
        const char *end = p;
        int d2 = 0;
        while (end < rb) {
            if (*end == '{') d2++;
            else if (*end == '}') d2--;
            else if (*end == ',' && d2 == 0) break;
            end++;
        }
        char cand[1024];
        size_t alen = (size_t)(end - p);
        if (pre_len + alen + strlen(suf) < sizeof(cand)) {
            memcpy(cand, pat, pre_len);
            memcpy(cand + pre_len, p, alen);
            strcpy(cand + pre_len + alen, suf);
            if (csgv_glob_match(cand, s)) return 1;
        }
        if (end >= rb) break;
        p = end + 1;
    }
    return 0;
}
/* 枚举 dir 下（非 . / ..）且文件名匹配 glob（glob 为 NULL/空则全部）的条目，
   每个条目生成 OBJ_PATH 句柄。返回 0 成功（*out_h），-1 表示目录无法打开。 */
int make_dir_stream(Vm *vm, const char *dir, const char *glob, int *out_h) {
    char pat[2048];
    size_t dl = dir ? strlen(dir) : 0;
    if (dl == 0 || dl + 4 >= sizeof(pat)) return -1;
    char sepc = (dir[dl - 1] == '\\' || dir[dl - 1] == '/') ? 0 : '\\';
    if (sepc) snprintf(pat, sizeof(pat), "%s\\*", dir);
    else snprintf(pat, sizeof(pat), "%s*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA(pat, &fd);
    if (fh == INVALID_HANDLE_VALUE) return -1;
    int cap = 16, cnt = 0;
    int32_t *handles = (int32_t *)malloc((size_t)cap * sizeof(int32_t));
    if (!handles) { FindClose(fh); return -1; }
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        if (glob && glob[0] && !csgv_glob_match(glob, fd.cFileName)) continue;
        char full[2048];
        if (sepc) snprintf(full, sizeof(full), "%s\\%s", dir, fd.cFileName);
        else snprintf(full, sizeof(full), "%s%s", dir, fd.cFileName);
        int ph = make_path_obj(vm, full);
        if (ph < 0) continue;
        if (cnt >= cap) {
            int ncap = cap * 2;
            int32_t *nh = (int32_t *)realloc(handles, (size_t)ncap * sizeof(int32_t));
            if (!nh) break;
            handles = nh; cap = ncap;
        }
        handles[cnt++] = ph;
    } while (FindNextFileA(fh, &fd));
    FindClose(fh);
    int sh = heap_alloc(vm, OBJ_DIR_STREAM);
    if (sh < 0) { free(handles); return -1; }
    Obj *so = heap_at(vm, sh);
    so->refs = handles;
    so->length = cnt;
    so->native_aux = 0;
    *out_h = sh;
    return 0;
}

/* ===== J4-D：classpath 资源的 java.net.URL / URLConnection 轻量模型 =====
   内部 URL 文本格式为 "csgvcp://<rootIndex>/<resourceName>"，rootIndex 对应
   cp_find_resource_roots() 的 classpath 根下标；openConnection()/getInputStream()
   直接按 root 读取字节，避免走 JDK 的 URLStreamHandler / 原生 socket 栈。 */

static int url_set_text(Obj *o, const char *s) {
    size_t n = strlen(s);
    char *cp = (char *)malloc(n + 1);
    if (!cp) return -1;
    memcpy(cp, s, n + 1);
    o->text = cp;
    o->text_owned = 1;
    return 0;
}

int make_url_obj(Vm *vm, int root_idx, const char *name) {
    int h = alloc_fake_instance(vm, "java/net/URL");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (!o) return -1;
    char buf[1280];
    snprintf(buf, sizeof(buf), CSGV_URL_PREFIX "%d/%s", root_idx, name);
    if (url_set_text(o, buf) != 0) return -1;
    return h;
}

int make_url_connection(Vm *vm, const char *url_text) {
    int h = alloc_fake_instance(vm, "java/net/URLConnection");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (!o) return -1;
    if (url_set_text(o, url_text) != 0) return -1;
    return h;
}

int parse_csgv_url(const char *t, int *root_idx, char *name_out, size_t name_cap) {
    if (!t) return -1;
    size_t pl = strlen(CSGV_URL_PREFIX);
    if (strncmp(t, CSGV_URL_PREFIX, pl) != 0) return -1;
    const char *p = t + pl;
    if (*p < '0' || *p > '9') return -1;
    int idx = 0;
    while (*p >= '0' && *p <= '9') { idx = idx * 10 + (*p - '0'); p++; }
    if (*p != '/' || p[1] == 0) return -1;
    p++;
    size_t nl = strlen(p);
    if (nl >= name_cap) return -1;
    memcpy(name_out, p, nl + 1);
    *root_idx = idx;
    return 0;
}

int make_url_enum(Vm *vm, const char *name, int single_root, int *out_h) {
    int *roots = NULL, n = 0;
    if (single_root >= 0) {
        roots = &single_root;
        n = 1;
    } else if (cp_find_resource_roots(vm->classpath, name, &roots, &n) != 0 || n <= 0) {
        int eh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
        if (eh < 0) return -1;
        *out_h = eh;
        return 0;
    }
    int eh = heap_alloc(vm, OBJ_URL_ENUM);
    if (eh < 0) { if (roots != &single_root) free(roots); return -1; }
    Obj *eo = heap_get(vm, eh);
    if (!eo) { if (roots != &single_root) free(roots); return -1; }
    eo->refs = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    if (!eo->refs) { if (roots != &single_root) free(roots); return -1; }
    int got = 0;
    for (int i = 0; i < n; i++) {
        int uh = make_url_obj(vm, roots[i], name);
        if (uh < 0) break;
        eo->refs[got++] = uh;
    }
    eo->length = got;
    eo->native_aux = 0;
    if (roots != &single_root) free(roots);
    *out_h = eh;
    return 0;
}

int make_url_stream(Vm *vm, const char *url_text) {
    int ridx = -1; char rname[1024];
    if (parse_csgv_url(url_text, &ridx, rname, sizeof(rname)) != 0) return -1;
    uint8_t *data = NULL; size_t dlen = 0;
    if (cp_read_resource_by_root(vm->classpath, ridx, rname, &data, &dlen) != 0 || !data) return -1;
    int sh = make_byte_array_input_stream(vm, data, dlen);
    free(data);
    return sh;
}

/* ===== 通用 JDK 动态代理：支持 Feign/Spring AOP 等 Proxy.newProxyInstance ===== */
static int proxy_find_iface_method(Vm *vm, LoadedClass *ifc, const char *name,
                                   const char *desc, LoadedClass **out_lc, int *out_mi,
                                   int depth) {
    if (!ifc || depth > 32) return 0;
    for (uint16_t i = 0; i < ifc->cf.methods_count; i++) {
        const MethodInfo *m = &ifc->cf.methods[i];
        if (m->access_flags & ACC_STATIC) continue;
        const char *mn = cf_utf8(&ifc->cf, m->name_index);
        const char *md = cf_utf8(&ifc->cf, m->desc_index);
        if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
            if (out_lc) *out_lc = ifc;
            if (out_mi) *out_mi = (int)i;
            return 1;
        }
    }
    for (uint16_t i = 0; i < ifc->cf.interfaces_count; i++) {
        const char *in = cp_class_utf8(&ifc->cf, ifc->cf.interfaces[i]);
        if (!in) continue;
        LoadedClass *sub = cl_load(vm->loader, in);
        if (sub && proxy_find_iface_method(vm, sub, name, desc, out_lc, out_mi, depth + 1))
            return 1;
    }
    return 0;
}
int proxy_implements(Vm *vm, Obj *po, const char *target, LoadedClass *target_lc) {
    if (!po || po->kind != OBJ_PROXY || !target) return 0;
    if (strcmp(target, "java/lang/Object") == 0) return 1;
    for (int i = 1; i <= po->length && po->refs; i++) {
        int ih = po->refs[i - 1];
        Obj *ico = ih >= 0 ? heap_get(vm, ih) : NULL;
        if (!ico || ico->kind != OBJ_CLASS || !ico->text) continue;
        if (strcmp(ico->text, target) == 0) return 1;
        LoadedClass *ilc = cl_load(vm->loader, ico->text);
        LoadedClass *tlc = target_lc ? target_lc : cl_load(vm->loader, target);
        if (ilc && tlc && class_is_subtype(vm, ilc, tlc)) return 1;
    }
    return 0;
}
/* 为动态代理生成按接口集合唯一的合成 Class 对象：OBJ_CLASS.native_aux=1 标记为代理类，
   refs/length 保存其实现的接口 Class 句柄，供 isAssignableFrom/getInterfaces/getSuperclass 使用。 */
int proxy_class_handle(Vm *vm, Obj *po) {
    if (!vm || !po || po->kind != OBJ_PROXY) return -1;
    unsigned int h = 2166136261u;
    for (int i = 0; i < po->length && po->refs; i++) {
        int ih = po->refs[i];
        Obj *ico = ih >= 0 ? heap_get(vm, ih) : NULL;
        const char *nm = (ico && ico->kind == OBJ_CLASS && ico->text) ? ico->text : "";
        for (const char *p = nm; *p; p++) {
            h ^= (unsigned char)*p;
            h *= 16777619u;
        }
        h ^= 0x1fu;
        h *= 16777619u;
    }
    char name[96];
    snprintf(name, sizeof(name), "jdk/proxy1/$Proxy$%08x", h);
    int ch = intern_class_obj(vm, name);
    if (ch < 0) return -1;
    Obj *co = heap_at(vm, ch);
    if (co->kind == OBJ_CLASS && !co->refs && po->length > 0 && po->refs) {
        co->length = po->length;
        co->refs = malloc((size_t)po->length * sizeof(int32_t));
        if (!co->refs) return -1;
        for (int i = 0; i < po->length; i++) co->refs[i] = po->refs[i];
        co->native_aux = 1; /* 0 号保留：-1 为 heap_alloc 默认 */
    }
    return ch;
}
/* 通用/反射式 JDK 动态代理调用：把 (owner,name,desc) 对应的接口方法分派给 InvocationHandler.invoke。
   args 为已按描述符顺序准备好的参数值（引用为 VAL_REF/VAL_NULL，基本类型为未装箱值）。
   成功返回 0，*ret_out 为按 desc 返回类型归一化后的结果（void 时全零）；
   异常已被外层处理器接管返回 2；其它失败返回 -1。 */
int proxy_invoke_reflect(Vm *vm, int proxy_h, const char *owner,
                                const char *name, const char *desc, Value *args, int nargs,
                                Value *ret_out) {
    if (ret_out) memset(ret_out, 0, sizeof(*ret_out));
    Obj *po = heap_get(vm, proxy_h);
    if (!po || po->kind != OBJ_PROXY) return -1;
    int hh = po->native_fd;
    Obj *ho = heap_get(vm, hh);
    if (!ho || !ho->inst_class) {
        fprintf(stderr, "csgv: proxy %s has no invocation handler\n", name);
        return -1;
    }
    /* 反射 Method 对象：优先在接口层次中找，Object 方法落到 java/lang/Object。 */
    LoadedClass *mlc = NULL; int mi = -1;
    if (owner && strcmp(owner, "java/lang/Object") == 0) {
        LoadedClass *olc = cl_load(vm->loader, "java/lang/Object");
        if (olc) {
            for (uint16_t i = 0; i < olc->cf.methods_count; i++) {
                const MethodInfo *m = &olc->cf.methods[i];
                const char *mn = cf_utf8(&olc->cf, m->name_index);
                const char *md = cf_utf8(&olc->cf, m->desc_index);
                if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
                    mlc = olc; mi = (int)i; break;
                }
            }
        }
    } else {
        for (int i = 1; i <= po->length && po->refs && !mlc; i++) {
            int ih = po->refs[i - 1];
            Obj *ico = ih >= 0 ? heap_get(vm, ih) : NULL;
            if (!ico || ico->kind != OBJ_CLASS || !ico->text) continue;
            LoadedClass *ilc = cl_load(vm->loader, ico->text);
            if (ilc) proxy_find_iface_method(vm, ilc, name, desc, &mlc, &mi, 0);
        }
        if (!mlc) {
            LoadedClass *olc = cl_load(vm->loader, "java/lang/Object");
            if (olc) {
                for (uint16_t i = 0; i < olc->cf.methods_count; i++) {
                    const MethodInfo *m = &olc->cf.methods[i];
                    const char *mn = cf_utf8(&olc->cf, m->name_index);
                    const char *md = cf_utf8(&olc->cf, m->desc_index);
                    if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
                        mlc = olc; mi = (int)i; break;
                    }
                }
            }
        }
    }
    if (!mlc || mi < 0) {
        fprintf(stderr, "csgv: proxy method not found %s.%s%s\n", owner ? owner : "?", name, desc);
        return -1;
    }
    int method_h = make_method_obj(vm, mlc, mi);
    if (method_h < 0) return -1;

    char atypes[64]; int atn = desc_arg_types(desc, atypes, 64);
    int an = (args && nargs > 0) ? nargs : 0;
    if (an > 64) an = 64;
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = an;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/Object");
    ao->refs = malloc((size_t)(an > 0 ? an : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < an; i++) {
        Value v = args[i];
        int oh = -1;
        if (v.kind == VAL_REF) oh = v.data;
        else if (v.kind == VAL_INT) {
            char bt = (i < atn) ? atypes[i] : 'I';
            if (bt == 'L' || bt == '[') bt = 'I';
            oh = box_primitive_value(vm, bt, (int64_t)(int32_t)v.data, 0.0);
        } else if (v.kind == VAL_LONG)
            oh = box_primitive_value(vm, 'J', (int64_t)v.ldata, 0.0);
        else if (v.kind == VAL_FLOAT)
            oh = box_primitive_value(vm, 'F', 0, (double)v.fdata);
        else if (v.kind == VAL_DOUBLE)
            oh = box_primitive_value(vm, 'D', 0, v.ddata);
        if (oh < 0) oh = -1;
        ao->refs[i] = oh;
    }
    /* invoke 可能声明在处理器的父类中（如 Lettuce 的 AbstractInvocationHandler.invoke），需沿继承链查找。 */
    const MethodInfo *im = NULL;
    LoadedClass *im_decl = NULL;
    if (select_impl(vm, ho->inst_class, "invoke",
            "(Ljava/lang/Object;Ljava/lang/reflect/Method;[Ljava/lang/Object;)Ljava/lang/Object;",
            &im_decl, &im) != 1)
        im = NULL;
    if (!im || !im->code || !im_decl) {
        fprintf(stderr, "csgv: proxy handler %s lacks invoke\n", ho->inst_class->name);
        return -1;
    }
    Value hargs[3];
    hargs[0] = v_ref(proxy_h);
    hargs[1] = v_ref(method_h);
    hargs[2] = v_ref(ah);
    Value rv; memset(&rv, 0, sizeof(rv));
    int ir = invoke_method_sync(vm, im_decl, im, hh, hargs, 3, &rv);
    if (ir != 0) return ir;
    char rt = desc_ret_type(desc);
    if (rt == 'V') return 0;
    if (rt == 'L' || rt == '[') {
        if (ret_out) *ret_out = (rv.kind == VAL_REF || rv.kind == VAL_NULL) ? rv : v_null();
        return 0;
    }
    Value uv; memset(&uv, 0, sizeof(uv));
    if (rv.kind == VAL_REF) {
        Obj *wo = heap_get(vm, rv.data);
        if (wo && wo->kind == OBJ_INSTANCE) wrapper_field_to_value(vm, wo, rt, &uv);
    } else if (rv.kind == VAL_INT || rv.kind == VAL_LONG ||
               rv.kind == VAL_FLOAT || rv.kind == VAL_DOUBLE) {
        uv = rv;
    }
    /* 归一化到与描述符返回类型匹配的 kind，调用方（栈压入或 Method.invoke 装箱）按此读取 */
    if (rt == 'J' && uv.kind != VAL_LONG) uv = v_long(uv.kind == VAL_INT ? uv.data : 0);
    else if (rt == 'D' && uv.kind != VAL_DOUBLE) uv = v_double(uv.kind == VAL_FLOAT ? (double)uv.fdata : 0.0);
    else if (rt == 'F' && uv.kind != VAL_FLOAT) uv = v_float(uv.kind == VAL_DOUBLE ? (float)uv.ddata : 0.0f);
    else if (rt != 'J' && rt != 'D' && rt != 'F' && uv.kind != VAL_INT) uv = v_int(0);
    if (ret_out) *ret_out = uv;
    return 0;
}

int proxy_invoke(Vm *vm, Frame *f, int proxy_h, const char *owner,
                        const char *name, const char *desc, int argc, uint32_t at) {
    (void)at; (void)argc;
    Value raw[64]; int an = 0;
    if (pop_method_args(f, desc, raw, &an) != 0) return -1;
    f->sp--; /* proxy receiver */
    Value rv; memset(&rv, 0, sizeof(rv));
    int ir = proxy_invoke_reflect(vm, proxy_h, owner, name, desc, raw, an, &rv);
    if (ir != 0) return ir;
    char rt = desc_ret_type(desc);
    if (rt == 'L' || rt == '[') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = rv;
        return 0;
    }
    return push_typed_result(f, rt, rv);
}

