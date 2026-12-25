#include "vm_internal.h"

/* 按调用点描述符取出参数类型；接受 int/long/float/double/boolean/String */
static int parse_indy_desc(const char *desc, char *kinds, int cap) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= cap) return -1;
        if (*p == 'I') {
            kinds[n++] = 'I';
            p++;
        } else if (*p == 'J') {
            kinds[n++] = 'J';
            p++;
        } else if (*p == 'F') {
            kinds[n++] = 'F';
            p++;
        } else if (*p == 'D') {
            kinds[n++] = 'D';
            p++;
        } else if (*p == 'Z') {
            kinds[n++] = 'Z';
            p++;
        } else if (*p == 'B' || *p == 'S') {
            kinds[n++] = 'I';
            p++;
        } else if (*p == 'C') {
            kinds[n++] = 'C';
            p++;
        } else if (*p == 'L') {
            const char *end = strchr(p, ';');
            if (!end) return -1;
            if ((size_t)(end - p) + 1 == 18 && strncmp(p, "Ljava/lang/String;", 18) == 0)
                kinds[n++] = 'S';
            else
                kinds[n++] = 'R';
            p = end + 1;
        } else if (*p == '[') {
            while (*p == '[') p++;
            if (*p == 'L') { const char *end = strchr(p, ';'); if (!end) return -1; p = end + 1; }
            else if (*p) p++;
            else return -1;
            kinds[n++] = 'R';
        } else {
            fprintf(stderr, "csgv: invokedynamic: unsupported parameter type '%c'\n", *p);
            return -1;
        }
    }
    if (*p != ')') return -1;
    return n;
}

/* String.valueOf 的语义：数值十进制、boolean 小写字面量、char 按 UTF-8 编码、null 是 "null" */
static int append_value(Vm *vm, Buffer *out, const Value *v, char kind) {
    char tmp[64];
    if (kind == 'C') {
        int32_t x;
        if (value_as_int(v, &x) != 0) return -1;
        uint32_t cp = (uint32_t)x & 0xFFFFu;
        uint8_t utf8[3];
        int n;
        if (cp < 0x80) {
            utf8[0] = (uint8_t)cp;
            n = 1;
        } else if (cp < 0x800) {
            utf8[0] = (uint8_t)(0xC0u | (cp >> 6));
            utf8[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
            n = 2;
        } else {
            utf8[0] = (uint8_t)(0xE0u | (cp >> 12));
            utf8[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            utf8[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
            n = 3;
        }
        buf_bytes(out, utf8, (size_t)n);
        return 0;
    }
    if (kind == 'I' || kind == 'Z') {
        int32_t x;
        if (value_as_int(v, &x) != 0) return -1;
        if (kind == 'Z') {
            const char *s = x ? "true" : "false";
            buf_bytes(out, (const uint8_t *)s, strlen(s));
            return 0;
        }
        int n = snprintf(tmp, sizeof(tmp), "%d", x);
        buf_bytes(out, (const uint8_t *)tmp, (size_t)n);
        return 0;
    }
    if (kind == 'J') {
        if (!v || v->kind != VAL_LONG) return -1;
        int n = snprintf(tmp, sizeof(tmp), "%" PRId64, v->ldata);
        buf_bytes(out, (const uint8_t *)tmp, (size_t)n);
        return 0;
    }
    if (kind == 'F') {
        float x;
        if (value_as_float(v, &x) != 0) return -1;
        format_finite_float(tmp, sizeof(tmp), (double)x);
        buf_bytes(out, (const uint8_t *)tmp, strlen(tmp));
        return 0;
    }
    if (kind == 'D') {
        if (!v || v->kind != VAL_DOUBLE) return -1;
        format_finite_float(tmp, sizeof(tmp), v->ddata);
        buf_bytes(out, (const uint8_t *)tmp, strlen(tmp));
        return 0;
    }
    if (kind == 'R') {
        if (!v || v->kind == VAL_NULL ||
            (v->kind == VAL_REF && v->data < 0)) {
            buf_bytes(out, (const uint8_t *)"null", 4);
            return 0;
        }
        if (v->kind == VAL_REF) {
            Obj *o = heap_get(vm, v->data);
            if (o && string_is_object(o)) {
                const char *s = string_text_of(o);
                if (!s) s = string_text_slow(vm, o);
                if (!s) s = "";
                buf_bytes(out, (const uint8_t *)s, strlen(s));
                return 0;
            }
            if (o && (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
                      o->kind == OBJ_METHOD_HANDLE) && o->text) {
                buf_bytes(out, (const uint8_t *)o->text, strlen(o->text));
                return 0;
            }
            if (o && o->inst_class && o->inst_class->name) {
                const char *s = o->inst_class->name;
                buf_bytes(out, (const uint8_t *)s, strlen(s));
                return 0;
            }
        }
        buf_bytes(out, (const uint8_t *)"null", 4);
        return 0;
    }
    const char *s = value_as_string(vm, v);
    if (!s) return -1;
    buf_bytes(out, (const uint8_t *)s, strlen(s));
    return 0;
}

/* makeConcatWithConstants / makeConcat：用描述符 + recipe 建好调用点 */
static int link_concat(ClassFile *cf, struct CsgCallSite *cs, const char *desc,
                       const BootstrapMethod *bsm, const char *bsm_name) {
    int argc = parse_indy_desc(desc, cs->arg_kind, INDY_MAX_ARGS);
    if (argc < 0) return -1;
    const char *ret = strchr(desc, ')');
    if (!ret || strcmp(ret + 1, "Ljava/lang/String;") != 0) {
        fprintf(stderr, "csgv: invokedynamic: %s must return String\n", bsm_name);
        return -1;
    }
    cs->arg_count = (uint8_t)argc;

    if (strcmp(bsm_name, "makeConcat") == 0) {
        cs->kind = INDY_KIND_CONCAT;
        return 0;
    }
    if (bsm->arg_count < 1) {
        fprintf(stderr, "csgv: makeConcatWithConstants needs a recipe argument\n");
        return -1;
    }
    uint16_t ridx = bsm->args[0];
    if (ridx == 0 || ridx >= cf->cp_count || cf->cp[ridx].tag != 8) {
        fprintf(stderr, "csgv: makeConcatWithConstants recipe is not a String constant\n");
        return -1;
    }
    cs->recipe = cf_utf8(cf, cf->cp[ridx].u.class_ref.name_index);
    if (!cs->recipe) return -1;
    cs->recipe_len = cf->cp[cf->cp[ridx].u.class_ref.name_index].u.utf8.len;

    int holes = 0;
    int marks = 0;
    for (uint16_t i = 0; i < cs->recipe_len; i++) {
        unsigned char b = (unsigned char)cs->recipe[i];
        if (b == 0x01) holes++;
        else if (b == 0x02) marks++;
    }
    if (holes != argc) {
        fprintf(stderr,
                "csgv: invokedynamic: recipe has %d arguments, descriptor has %d\n",
                holes, argc);
        return -1;
    }
    if (marks != (int)bsm->arg_count - 1) {
        fprintf(stderr,
                "csgv: invokedynamic: recipe uses %d constants, bootstrap provides %d\n",
                marks, (int)bsm->arg_count - 1);
        return -1;
    }
    for (uint16_t i = 1; i < bsm->arg_count; i++) {
        uint16_t ci = bsm->args[i];
        if (ci == 0 || ci >= cf->cp_count) return -1;
        CpEntry *ce = &cf->cp[ci];
        if (ce->tag != 8) {
            fprintf(stderr, "csgv: invokedynamic: unsupported bootstrap constant (tag %d)\n",
                    ce->tag);
            return -1;
        }
        cs->kconst[cs->kconst_count++] = cf_utf8(cf, ce->u.class_ref.name_index);
    }
    cs->kind = INDY_KIND_CONCAT_CONST;
    return 0;
}

/* ObjectMethods.bootstrap：record 合成的 equals/hashCode/toString。
   invokedynamic 描述符首个参数是 record 实例自身；names 为记录组件名的 ';' 列表，
   组件值直接从实例字段读取（bootstrap 的 MethodHandle 是 REF_getField）。 */
static int link_record(ClassFile *cf, struct CsgCallSite *cs, const char *name,
                       const char *desc, const BootstrapMethod *bsm) {
    int argc = parse_indy_desc(desc, cs->arg_kind, INDY_MAX_ARGS);
    if (argc < 1) return -1;
    cs->arg_count = (uint8_t)argc;
    if (strcmp(name, "hashCode") == 0) cs->rec_op = 1;
    else if (strcmp(name, "equals") == 0) cs->rec_op = 2;
    else if (strcmp(name, "toString") == 0) cs->rec_op = 3;
    else {
        fprintf(stderr, "csgv: unsupported record indy method %s\n", name ? name : "?");
        return -1;
    }
    if (bsm->arg_count < 3) {
        fprintf(stderr, "csgv: ObjectMethods.bootstrap needs >= 3 arguments\n");
        return -1;
    }
    uint16_t cidx = bsm->args[0];
    if (cidx == 0 || cidx >= cf->cp_count || cf->cp[cidx].tag != 7) {
        fprintf(stderr, "csgv: ObjectMethods.bootstrap record class arg is malformed\n");
        return -1;
    }
    const char *cname = cf_utf8(cf, cf->cp[cidx].u.class_ref.name_index);
    uint16_t sidx = bsm->args[1];
    if (sidx == 0 || sidx >= cf->cp_count || cf->cp[sidx].tag != 8) {
        fprintf(stderr, "csgv: ObjectMethods.bootstrap names arg is malformed\n");
        return -1;
    }
    const char *names = cf_utf8(cf, cf->cp[sidx].u.class_ref.name_index);
    if (!cname || !names) return -1;
    cs->recipe = names;
    cs->recipe_len = 0;
    cs->kconst[0] = cname;
    cs->kconst_count = 1;
    cs->kind = INDY_KIND_RECORD;
    return 0;
}

/* ---------------- LambdaMetafactory：运行时合成代理类 ---------------- */

int find_field_index(const ClassFile *cf, const char *name);
int instance_slot_index(const ClassFile *cf, int field_index);
int instance_base(Vm *vm, LoadedClass *lc);
int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc);
int desc_arg_slots(const char *d);
int desc_is_wide(const char *desc);
int desc_slot_width(const char *desc);
int proxy_implements(Vm *vm, Obj *po, const char *target, LoadedClass *target_lc);
Value vm_alloc_exception(Vm *vm, const char *class_name);
Value obj_field_value_any(Vm *vm, Obj *o, const char *fld);
int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc);
int alloc_fake_instance(Vm *vm, const char *class_name);
static int record_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs);
/* 动态追加常量池项（合成类不会写回磁盘，只需让 VM 自己能解析） */
static void syn_cp_ensure(ClassFile *cf) {
    if (cf->cp_count == 0) {
        cf->cp = calloc(1, sizeof(CpEntry));
        if (cf->cp) cf->cp_count = 1;
    }
}

static uint16_t syn_cp_add(ClassFile *cf, uint8_t tag, uint16_t a, uint16_t b,
                           const char *utf8) {
    syn_cp_ensure(cf);
    if (!cf->cp) return 0;
    CpEntry *tmp = realloc(cf->cp, (size_t)(cf->cp_count + 1) * sizeof(CpEntry));
    if (!tmp) return 0;
    cf->cp = tmp;
    CpEntry *e = &cf->cp[cf->cp_count];
    memset(e, 0, sizeof(*e));
    e->tag = tag;
    if (tag == 1) {
        size_t n = strlen(utf8 ? utf8 : "");
        e->u.utf8.bytes = malloc(n + 1);
        if (!e->u.utf8.bytes) return 0;
        memcpy(e->u.utf8.bytes, utf8 ? utf8 : "", n + 1);
        e->u.utf8.len = (uint16_t)n;
    } else if (tag == 7 || tag == 8 || tag == 16 || tag == 19 || tag == 20) {
        e->u.class_ref.name_index = a;
    } else if (tag == 15) {
        e->u.handle.ref_kind = (uint8_t)a;
        e->u.handle.ref_index = b;
    } else {
        e->u.ref.class_index = a;
        e->u.ref.name_and_type_index = b;
    }
    return cf->cp_count++;
}

static uint16_t syn_cp_utf8(ClassFile *cf, const char *s) {
    return syn_cp_add(cf, 1, 0, 0, s);
}

static uint16_t syn_cp_class(ClassFile *cf, const char *name) {
    uint16_t ni = syn_cp_utf8(cf, name);
    return syn_cp_add(cf, 7, ni, 0, NULL);
}

static uint16_t syn_cp_nat(ClassFile *cf, const char *name, const char *desc) {
    uint16_t ni = syn_cp_utf8(cf, name);
    uint16_t di = syn_cp_utf8(cf, desc);
    return syn_cp_add(cf, 12, ni, di, NULL);
}

static uint16_t syn_cp_ref(ClassFile *cf, uint8_t tag, const char *cls,
                           const char *name, const char *desc) {
    uint16_t ci = syn_cp_class(cf, cls);
    uint16_t ni = syn_cp_nat(cf, name, desc);
    return syn_cp_add(cf, tag, ci, ni, NULL);
}

/* 字段/方法描述符里的一个类型 → 下一个类型的位置 */
static const char *desc_type_end(const char *p) {
    if (!p || !*p) return p;
    while (*p == '[') p++;
    if (*p == 'L') {
        while (*p && *p != ';') p++;
        if (*p == ';') p++;
        return p;
    }
    return p + 1;
}

static int parse_factory_desc(const char *desc, char *kinds, int cap) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= cap) return -1;
        kinds[n++] = *p;
        p = desc_type_end(p);
    }
    return *p == ')' ? n : -1;
}

static uint8_t desc_load_opcode(const char *p) {
    if (*p == 'J') return 0x16;
    if (*p == 'F') return 0x17;
    if (*p == 'D') return 0x18;
    if (*p == 'L' || *p == '[') return 0x19;
    return 0x15;
}

/* 取下一个压栈值在实现方法句柄处期望的类型。实例方法句柄的接收者不在
   impl_desc 形参表中，因此由 receiver_pending 单独补一个 owner 类型。 */
static const char *lambda_next_target(int *receiver_pending,
                                      const char *receiver_desc,
                                      const char **params,
                                      const char **target_end) {
    if (*receiver_pending) {
        *receiver_pending = 0;
        *target_end = receiver_desc + strlen(receiver_desc);
        return receiver_desc;
    }
    const char *start = *params;
    if (!start || *start == ')' || !*start) {
        *target_end = start;
        return NULL;
    }
    *target_end = desc_type_end(start);
    *params = *target_end;
    return start;
}

/* 泛型擦除后 SAM 可能以 Object 传参，而实现句柄要求 String 等窄类型；
   csgv 自己的 lambda 代理不像 JDK LambdaMetafactory 那样动态生成桥接方法，
   因此在转发调用前显式插入 checkcast。 */
const char *primitive_wrapper_internal(char desc);
static void emit_lambda_cast(ClassFile *cf, Buffer *code,
                             const char *source, const char *target,
                             size_t target_len) {
    if (!cf || !code || !target || target_len == 0) return;
    if (target[0] != 'L' && target[0] != '[') {
        if (source && (source[0] == 'L' || source[0] == '[')) {
            const char *wrapper = primitive_wrapper_internal(target[0]);
            if (!wrapper) return;
            uint16_t cidx = syn_cp_class(cf, wrapper);
            buf_u1(code, 0xc0); /* checkcast */
            buf_u2(code, cidx);
            const char *vn = NULL;
            switch (target[0]) {
                case 'Z': vn = "booleanValue"; break;
                case 'B': vn = "byteValue"; break;
                case 'C': vn = "charValue"; break;
                case 'S': vn = "shortValue"; break;
                case 'I': vn = "intValue"; break;
                case 'J': vn = "longValue"; break;
                case 'F': vn = "floatValue"; break;
                case 'D': vn = "doubleValue"; break;
                default: break;
            }
            if (!vn) return;
            char md[32];
            snprintf(md, sizeof(md), "()%c", target[0]);
            uint16_t r = syn_cp_ref(cf, 10, wrapper, vn, md);
            buf_u1(code, 0xb6); /* invokevirtual */
            buf_u2(code, r);
        }
        return;
    }
    if (source) {
        size_t source_len = strlen(source);
        if (source_len == target_len &&
            strncmp(source, target, target_len) == 0) {
            return;
        }
    }

    char name[256];
    const char *name_start = target;
    size_t name_len = target_len;
    if (target[0] == 'L') {
        name_start = target + 1;
        name_len = target_len > 2 ? target_len - 2 : 0;
    }
    if (name_len == 0 || name_len >= sizeof(name)) return;
    memcpy(name, name_start, name_len);
    name[name_len] = 0;

    uint16_t class_index = syn_cp_class(cf, name);
    buf_u1(code, 0xc0); /* checkcast */
    buf_u2(code, class_index);
}

const char *primitive_wrapper_internal(char desc) {
    switch (desc) {
        case 'Z': return "java/lang/Boolean";
        case 'B': return "java/lang/Byte";
        case 'C': return "java/lang/Character";
        case 'S': return "java/lang/Short";
        case 'I': return "java/lang/Integer";
        case 'J': return "java/lang/Long";
        case 'F': return "java/lang/Float";
        case 'D': return "java/lang/Double";
        default: return NULL;
    }
}

int primitive_class_binary_name(const char *name) {
    if (!name) return 0;
    static const char *const names[] = {
        "boolean", "byte", "char", "short", "int",
        "long", "float", "double", "void", NULL
    };
    for (int i = 0; names[i]; i++) {
        if (strcmp(name, names[i]) == 0) return 1;
    }
    return 0;
}

/* 方法引用实现句柄可能返回原始值，而特化 SAM 返回包装类型/Object。
   JDK LambdaMetafactory 会做装箱适配；csgv 代理在返回前显式 valueOf。 */
static void emit_lambda_return_box(ClassFile *cf, Buffer *code,
                                   const char *impl_desc,
                                   const char *sam_desc) {
    if (!cf || !code || !impl_desc || !sam_desc) return;
    const char *impl_ret = strrchr(impl_desc, ')');
    const char *sam_ret = strrchr(sam_desc, ')');
    if (!impl_ret || !sam_ret) return;
    impl_ret++;
    sam_ret++;
    if (*sam_ret != 'L' && *sam_ret != '[') return;
    const char *wrapper = primitive_wrapper_internal(*impl_ret);
    if (!wrapper) return;

    char md[160];
    int n = snprintf(md, sizeof(md), "(%c)L%s;", *impl_ret, wrapper);
    if (n <= 0 || (size_t)n >= sizeof(md)) return;
    uint16_t ref = syn_cp_ref(cf, 10, wrapper, "valueOf", md);
    buf_u1(code, 0xb8); /* invokestatic */
    buf_u2(code, ref);
}

static char primitive_of_wrapper_return(const char *ret) {
    static const struct { const char *name; char desc; } wrappers[] = {
        { "java/lang/Boolean", 'Z' },
        { "java/lang/Byte", 'B' },
        { "java/lang/Character", 'C' },
        { "java/lang/Short", 'S' },
        { "java/lang/Integer", 'I' },
        { "java/lang/Long", 'J' },
        { "java/lang/Float", 'F' },
        { "java/lang/Double", 'D' }
    };
    if (!ret || ret[0] != 'L') return 0;
    size_t len = strlen(ret);
    if (len < 3 || ret[len - 1] != ';') return 0;
    for (size_t i = 0; i < sizeof(wrappers) / sizeof(wrappers[0]); i++) {
        size_t n = strlen(wrappers[i].name);
        if (len == n + 2 && strncmp(ret + 1, wrappers[i].name, n) == 0)
            return wrappers[i].desc;
    }
    return 0;
}

/* 反向适配：实现句柄返回包装引用，而 SAM 返回原始类型时，生成
   checkcast Wrapper + Wrapper.xxxValue()。 */
static void emit_lambda_return_unbox(ClassFile *cf, Buffer *code,
                                     const char *impl_desc,
                                     const char *sam_desc) {
    if (!cf || !code || !impl_desc || !sam_desc) return;
    const char *impl_ret = strrchr(impl_desc, ')');
    const char *sam_ret = strrchr(sam_desc, ')');
    if (!impl_ret || !sam_ret) return;
    impl_ret++;
    sam_ret++;
    if (*sam_ret == 'L' || *sam_ret == '[' || *sam_ret == 'V') return;

    char prim = primitive_of_wrapper_return(impl_ret);
    const char *wrapper = primitive_wrapper_internal(prim);
    if (!wrapper) return;

    uint16_t class_index = syn_cp_class(cf, wrapper);
    buf_u1(code, 0xc0); /* checkcast */
    buf_u2(code, class_index);

    char method[32];
    const char *value_name;
    switch (prim) {
        case 'Z': value_name = "booleanValue"; break;
        case 'B': value_name = "byteValue"; break;
        case 'C': value_name = "charValue"; break;
        case 'S': value_name = "shortValue"; break;
        case 'I': value_name = "intValue"; break;
        case 'J': value_name = "longValue"; break;
        case 'F': value_name = "floatValue"; break;
        case 'D': value_name = "doubleValue"; break;
        default: return;
    }
    int n = snprintf(method, sizeof(method), "()%c", prim);
    if (n <= 0 || (size_t)n >= sizeof(method)) return;
    uint16_t ref = syn_cp_ref(cf, 10, wrapper, value_name, method);
    buf_u1(code, 0xb6); /* invokevirtual */
    buf_u2(code, ref);
}

static const char *cp_class_utf8(const ClassFile *cf, uint16_t idx);

/* 生成 lambda 代理类：实现 iface，SAM 方法把捕获字段 + 参数转发给 impl。 */
static LoadedClass *build_lambda_class(Vm *vm, const char *iface,
                                       const char *sam_name, const char *sam_desc,
                                       const char *factory_desc,
                                       const char *impl_owner, const char *impl_name,
                                       const char *impl_desc, uint8_t ref_kind,
                                       int impl_owner_iface,
                                       const char **markers, int marker_n,
                                       const char *inst_desc, const char *capturing) {
    static int lambda_seq;
    if (!vm || !vm->loader || !iface || !sam_name || !sam_desc || !factory_desc ||
        !impl_owner || !impl_name || !impl_desc) {
        return NULL;
    }
    char cname[64];
    for (int attempt = 0; attempt < 100000; attempt++) {
        snprintf(cname, sizeof(cname), "$$Lambda$%d", lambda_seq++);
        if (!cl_find_any(vm->loader, cname)) break;
    }

    if (getenv("CSG_DEBUG_LAMBDA")) fprintf(stderr, "[lambda] %s iface=%s sam=%s%s impl=%s.%s%s kind=%d bound=%s\n", cname, iface, sam_name, sam_desc, impl_owner, impl_name, impl_desc, (int)ref_kind, factory_desc);
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    uint16_t this_cls = syn_cp_class(&cf, cname);
    uint16_t super_cls = syn_cp_class(&cf, "java/lang/Object");
    uint16_t iface_cls = syn_cp_class(&cf, iface);
    if (!this_cls || !super_cls || !iface_cls) {
        cf_free(&cf);
        return NULL;
    }
    cf.access_flags = 0x0021; /* public super */
    cf.this_class = this_cls;
    cf.super_class = super_cls;
    cf.interfaces_count = (uint16_t)(1 + (marker_n > 0 ? marker_n : 0));
    cf.interfaces = calloc(cf.interfaces_count, sizeof(uint16_t));
    if (!cf.interfaces) { cf_free(&cf); return NULL; }
    cf.interfaces[0] = iface_cls;
    for (int xi = 0; xi < marker_n; xi++) {
        uint16_t mc = syn_cp_class(&cf, markers[xi]);
        if (!mc) { cf_free(&cf); return NULL; }
        cf.interfaces[1 + xi] = mc;
    }

    /* 捕获参数 → 私有字段 arg$0.. */
    const char *caps[64];
    const char *cape[64];
    int cap_n = 0;
    const char *p = factory_desc + 1;
    while (*p && *p != ')') {
        if (cap_n >= 64) {
            fprintf(stderr, "csgv: too many lambda captures\n");
            cf_free(&cf);
            return NULL;
        }
        caps[cap_n] = p;
        cape[cap_n] = desc_type_end(p);
        cap_n++;
        p = cape[cap_n - 1];
    }
    cf.fields_count = (uint16_t)cap_n;
    if (cap_n > 0) {
        cf.fields = calloc((size_t)cap_n, sizeof(FieldInfo));
        if (!cf.fields) { cf_free(&cf); return NULL; }
    }
    for (int i = 0; i < cap_n; i++) {
        char fname[32];
        snprintf(fname, sizeof(fname), "arg$%d", i);
        size_t dlen = (size_t)(cape[i] - caps[i]);
        char dbuf[256];
        if (dlen >= sizeof(dbuf)) {
            fprintf(stderr, "csgv: lambda capture descriptor too long\n");
            cf_free(&cf);
            return NULL;
        }
        memcpy(dbuf, caps[i], dlen);
        dbuf[dlen] = 0;
        cf.fields[i].access_flags = 0x0012; /* private final */
        cf.fields[i].name_index = syn_cp_utf8(&cf, fname);
        cf.fields[i].desc_index = syn_cp_utf8(&cf, dbuf);
        if (!cf.fields[i].name_index || !cf.fields[i].desc_index) {
            cf_free(&cf);
            return NULL;
        }
    }

    /* SAM 方法体 */
    uint16_t sam_name_i = syn_cp_utf8(&cf, sam_name);
    uint16_t sam_desc_i = syn_cp_utf8(&cf, sam_desc);
    Buffer code;
    buf_init(&code);
    int stack = 0;
    int slot = 1;

    int receiver_pending = (ref_kind == 5 || ref_kind == 7 || ref_kind == 9);
    char receiver_desc[256];
    const char *impl_params = strchr(impl_desc, '(');
    impl_params = impl_params ? impl_params + 1 : impl_desc;
    if (receiver_pending) {
        snprintf(receiver_desc, sizeof(receiver_desc), "L%s;", impl_owner);
    } else {
        receiver_desc[0] = 0;
    }

    if (ref_kind == 8) {
        uint16_t owner_i = syn_cp_class(&cf, impl_owner);
        buf_u1(&code, 0xbb); /* new */
        buf_u2(&code, owner_i);
        buf_u1(&code, 0x59); /* dup */
        stack = 2;
    }
    for (int i = 0; i < cap_n; i++) {
        buf_u1(&code, 0x2a); /* aload_0 */
        char fname[32];
        snprintf(fname, sizeof(fname), "arg$%d", i);
        size_t dlen = (size_t)(cape[i] - caps[i]);
        char dbuf[256];
        memcpy(dbuf, caps[i], dlen);
        dbuf[dlen] = 0;
        uint16_t fr = syn_cp_ref(&cf, 9, cname, fname, dbuf);
        buf_u1(&code, 0xb4); /* getfield */
        buf_u2(&code, fr);
        stack += desc_slot_width(dbuf);

        const char *target_end = NULL;
        const char *target = lambda_next_target(&receiver_pending,
                                                receiver_desc, &impl_params,
                                                &target_end);
        emit_lambda_cast(&cf, &code, dbuf, target,
                         target_end ? (size_t)(target_end - target) : 0);
    }
    {
        const char *q = sam_desc + 1;
        while (*q && *q != ')') {
            const char *q_end = desc_type_end(q);
            char sbuf[256];
            size_t q_len = (size_t)(q_end - q);
            if (q_len >= sizeof(sbuf)) q_len = sizeof(sbuf) - 1;
            memcpy(sbuf, q, q_len);
            sbuf[q_len] = 0;

            buf_u1(&code, desc_load_opcode(q));
            buf_u1(&code, (uint8_t)slot);
            stack += desc_is_wide(q) ? 2 : 1;
            slot += desc_is_wide(q) ? 2 : 1;

            const char *target_end = NULL;
            const char *target = lambda_next_target(&receiver_pending,
                                                    receiver_desc, &impl_params,
                                                    &target_end);
            emit_lambda_cast(&cf, &code, sbuf, target,
                             target_end ? (size_t)(target_end - target) : 0);
            q = q_end;
        }
    }

    uint16_t impl_ref = 0;
    uint8_t impl_ref_tag = (ref_kind == 9 || (impl_owner_iface &&
                                              (ref_kind == 6 || ref_kind == 7)))
                                ? 11
                                : 10;
    if (ref_kind == 6) {
        impl_ref = syn_cp_ref(&cf, impl_ref_tag, impl_owner, impl_name, impl_desc);
        buf_u1(&code, 0xb8);
        buf_u2(&code, impl_ref);
    } else if (ref_kind == 5) {
        impl_ref = syn_cp_ref(&cf, impl_ref_tag, impl_owner, impl_name, impl_desc);
        buf_u1(&code, 0xb6);
        buf_u2(&code, impl_ref);
    } else if (ref_kind == 7) {
        impl_ref = syn_cp_ref(&cf, impl_ref_tag, impl_owner, impl_name, impl_desc);
        buf_u1(&code, 0xb7);
        buf_u2(&code, impl_ref);
    } else if (ref_kind == 9) {
        impl_ref = syn_cp_ref(&cf, 11, impl_owner, impl_name, impl_desc);
        int count = 1 + desc_arg_slots(impl_desc);
        if (count > 255) count = 255;
        buf_u1(&code, 0xb9);
        buf_u2(&code, impl_ref);
        buf_u1(&code, (uint8_t)count);
        buf_u1(&code, 0);
    } else if (ref_kind == 8) {
        impl_ref = syn_cp_ref(&cf, 10, impl_owner, "<init>", impl_desc);
        buf_u1(&code, 0xb7);
        buf_u2(&code, impl_ref);
    } else {
        fprintf(stderr, "csgv: unsupported lambda impl handle kind %u\n", ref_kind);
        buf_free(&code);
        cf_free(&cf);
        return NULL;
    }

    const char *ret = strchr(sam_desc, ')');
    ret = ret ? ret + 1 : "V";
    emit_lambda_return_box(&cf, &code, impl_desc, sam_desc);
    emit_lambda_return_unbox(&cf, &code, impl_desc, sam_desc);
    if (*ret == 'V') buf_u1(&code, 0xb1);
    else if (*ret == 'J') buf_u1(&code, 0xad);
    else if (*ret == 'F') buf_u1(&code, 0xae);
    else if (*ret == 'D') buf_u1(&code, 0xaf);
    else if (*ret == 'L' || *ret == '[') buf_u1(&code, 0xb0);
    else buf_u1(&code, 0xac);

    /* 可序列化 lambda：像 JDK 的 InnerClassLambdaMetafactory 一样生成
     * private final Object writeReplace()，返回 java.lang.invoke.SerializedLambda，
     * 让 ObjectOutputStream/MyBatis-Plus LambdaUtils.extract 能还原实现方法信息。 */
    int want_wr = 0;
    for (int xi = 0; xi < marker_n; xi++) {
        if (markers[xi] && strcmp(markers[xi], "java/io/Serializable") == 0) { want_wr = 1; break; }
    }
    Buffer wr;
    buf_init(&wr);
    uint16_t wr_name_i = 0, wr_desc_i = 0;
    if (want_wr && capturing && inst_desc) {
        const char *sl = "java/lang/invoke/SerializedLambda";
        uint16_t sl_cls = syn_cp_class(&cf, sl);
        wr_name_i = syn_cp_utf8(&cf, "writeReplace");
        wr_desc_i = syn_cp_utf8(&cf, "()Ljava/lang/Object;");
        uint16_t c_cap = syn_cp_class(&cf, capturing);
        uint16_t s_iface = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, iface), 0, NULL);
        uint16_t s_sam = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, sam_name), 0, NULL);
        uint16_t s_samd = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, sam_desc), 0, NULL);
        uint16_t s_own = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, impl_owner), 0, NULL);
        uint16_t s_imn = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, impl_name), 0, NULL);
        uint16_t s_imd = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, impl_desc), 0, NULL);
        uint16_t s_inst = syn_cp_add(&cf, 8, syn_cp_utf8(&cf, inst_desc), 0, NULL);
        uint16_t obj_cls = syn_cp_class(&cf, "java/lang/Object");
        uint16_t ctor_ref = syn_cp_ref(&cf, 10, sl, "<init>",
            "(Ljava/lang/Class;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
            "ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
            "[Ljava/lang/Object;)V");
        buf_u1(&wr, 0xbb); buf_u2(&wr, sl_cls);       /* new SerializedLambda */
        buf_u1(&wr, 0x59);                            /* dup */
        buf_u1(&wr, 0x13); buf_u2(&wr, c_cap);        /* ldc_w capturingClass */
        buf_u1(&wr, 0x13); buf_u2(&wr, s_iface);
        buf_u1(&wr, 0x13); buf_u2(&wr, s_sam);
        buf_u1(&wr, 0x13); buf_u2(&wr, s_samd);
        buf_u1(&wr, 0x11); buf_u2(&wr, (uint16_t)ref_kind); /* sipush implMethodKind */
        buf_u1(&wr, 0x13); buf_u2(&wr, s_own);
        buf_u1(&wr, 0x13); buf_u2(&wr, s_imn);
        buf_u1(&wr, 0x13); buf_u2(&wr, s_imd);
        buf_u1(&wr, 0x13); buf_u2(&wr, s_inst);
        buf_u1(&wr, 0x11); buf_u2(&wr, (uint16_t)cap_n);
        buf_u1(&wr, 0xbd); buf_u2(&wr, obj_cls);      /* anewarray Object */
        for (int i = 0; i < cap_n; i++) {
            char fname[32];
            snprintf(fname, sizeof(fname), "arg$%d", i);
            size_t dlen = (size_t)(cape[i] - caps[i]);
            char dbuf[256];
            memcpy(dbuf, caps[i], dlen);
            dbuf[dlen] = 0;
            buf_u1(&wr, 0x59);                        /* dup */
            buf_u1(&wr, 0x11); buf_u2(&wr, (uint16_t)i);
            buf_u1(&wr, 0x2a);                        /* aload_0 */
            uint16_t fr = syn_cp_ref(&cf, 9, cname, fname, dbuf);
            buf_u1(&wr, 0xb4); buf_u2(&wr, fr);       /* getfield arg$i */
            if (dbuf[0] != 'L' && dbuf[0] != '[') {
                const char *wrap = primitive_wrapper_internal(dbuf[0]);
                if (wrap) {
                    char vd[64];
                    snprintf(vd, sizeof(vd), "(%c)L%s;", dbuf[0], wrap);
                    uint16_t vr = syn_cp_ref(&cf, 10, wrap, "valueOf", vd);
                    buf_u1(&wr, 0xb8); buf_u2(&wr, vr); /* invokestatic valueOf */
                }
            }
            buf_u1(&wr, 0x53);                        /* aastore */
        }
        buf_u1(&wr, 0xb7); buf_u2(&wr, ctor_ref);     /* invokespecial <init> */
        buf_u1(&wr, 0xb0);                            /* areturn */
    }

    cf.methods_count = (uint16_t)(wr.len > 0 ? 2 : 1);
    cf.methods = calloc(cf.methods_count, sizeof(MethodInfo));
    if (!cf.methods) {
        buf_free(&code);
        buf_free(&wr);
        cf_free(&cf);
        return NULL;
    }
    if (wr.len > 0) {
        MethodInfo *wm = &cf.methods[1];
        wm->access_flags = 0x0012; /* private final */
        wm->name_index = wr_name_i;
        wm->desc_index = wr_desc_i;
        wm->max_stack = 24;
        wm->max_locals = 1;
        wm->code_len = (uint32_t)wr.len;
        wm->code = wr.data; /* 所有权转移 */
        wr.data = NULL;
    }
    buf_free(&wr);
    MethodInfo *m = &cf.methods[0];
    m->access_flags = 0x0001; /* public */
    m->name_index = sam_name_i;
    m->desc_index = sam_desc_i;
    m->max_stack = (uint16_t)(stack + 2 > 255 ? 255 : stack + 2);
    m->max_locals = (uint16_t)(slot > 255 ? 255 : slot);
    m->code_len = (uint32_t)code.len;
    m->code = code.data; /* 所有权转移 */
    code.data = NULL;
    buf_free(&code);

    LoadedClass *lc = cl_define_synthetic(vm->loader, &cf, cname);
    if (!lc) {
        fprintf(stderr, "csgv: failed to define lambda class %s\n", cname);
        return NULL;
    }
    return lc;
}

static const char *cf_method_type_desc(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 16) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

static int link_lambda(Vm *vm, ClassFile *cf, struct CsgCallSite *cs,
                       const char *name, const char *desc,
                       const BootstrapMethod *bsm, const char *bname) {
    if (bsm->arg_count < 3) {
        fprintf(stderr, "csgv: LambdaMetafactory needs 3 bootstrap arguments\n");
        return -1;
    }
    const char *sam_desc = cf_method_type_desc(cf, bsm->args[0]);
    const char *inst_desc = cf_method_type_desc(cf, bsm->args[2]);
    uint8_t impl_kind = 0;
    uint16_t impl_ref_index = 0;
    if (!sam_desc || !inst_desc ||
        cf_method_handle(cf, bsm->args[1], &impl_kind, &impl_ref_index) != 0) {
        fprintf(stderr, "csgv: LambdaMetafactory bootstrap arguments are malformed\n");
        return -1;
    }
    const char *impl_desc = NULL;
    const char *impl_name = ref_full(cf, impl_ref_index, &impl_desc);
    const char *impl_owner = cf_ref_class_name(cf, impl_ref_index);
    if (!impl_name || !impl_desc || !impl_owner) {
        fprintf(stderr, "csgv: LambdaMetafactory impl handle is malformed\n");
        return -1;
    }
    const char *ret = strchr(desc, ')');
    if (!ret || ret[1] != 'L') {
        fprintf(stderr, "csgv: lambda call site must return an interface\n");
        return -1;
    }
    const char *semi = strchr(ret + 2, ';');
    if (!semi || semi == ret + 2) {
        fprintf(stderr, "csgv: bad lambda interface descriptor %s\n", desc);
        return -1;
    }
    char iface[256];
    size_t n = (size_t)(semi - (ret + 2));
    if (n >= sizeof(iface)) {
        fprintf(stderr, "csgv: lambda interface name too long\n");
        return -1;
    }
    memcpy(iface, ret + 2, n);
    iface[n] = 0;

    int cap_n = parse_factory_desc(desc, cs->arg_kind, INDY_MAX_ARGS);
    if (cap_n < 0) {
        fprintf(stderr, "csgv: bad lambda factory descriptor %s\n", desc);
        return -1;
    }
    cs->arg_count = (uint8_t)cap_n;
    cs->lambda_bound_receiver =
        (uint8_t)(cap_n > 0 && (impl_kind == 5 || impl_kind == 7 || impl_kind == 9));
    int impl_owner_iface =
        (impl_ref_index > 0 && impl_ref_index < cf->cp_count &&
         cf->cp[impl_ref_index].tag == 11);

    const char *markers[16]; int marker_n = 0;
    if (strcmp(bname, "altMetafactory") == 0) {
        int flags = 0;
        if (bsm->arg_count >= 4 && bsm->args[3] < cf->cp_count &&
            cf->cp[bsm->args[3]].tag == 3) {
            CpEntry *fe = &cf->cp[bsm->args[3]];
            flags = (int)(((uint32_t)fe->u.integer.hi << 16) | fe->u.integer.lo);
        }
        if ((flags & 1) && marker_n < 16) markers[marker_n++] = "java/io/Serializable";
        if ((flags & 2) && bsm->arg_count >= 5 &&
            bsm->args[4] < cf->cp_count && cf->cp[bsm->args[4]].tag == 3) {
            CpEntry *me = &cf->cp[bsm->args[4]];
            int mc = (int)(((uint32_t)me->u.integer.hi << 16) | me->u.integer.lo);
            for (int mi = 0; mi < mc && 5 + mi < bsm->arg_count && marker_n < 16; mi++) {
                uint16_t ci = bsm->args[5 + mi];
                if (ci < cf->cp_count && cf->cp[ci].tag == 7) {
                    const char *mn = cf_utf8(cf, cf->cp[ci].u.class_ref.name_index);
                    if (mn) markers[marker_n++] = mn;
                }
            }
        }
    }
    LoadedClass *lc = build_lambda_class(vm, iface, name, sam_desc, desc,
                                         impl_owner, impl_name, impl_desc,
                                         impl_kind, impl_owner_iface,
                                         markers, marker_n, inst_desc,
                                         cp_class_utf8(cf, cf->this_class));
    if (!lc) return -1;
    cs->lambda_class = lc;
    cs->kind = INDY_KIND_LAMBDA;
    return 0;
}

/* 分配代理对象并写入捕获值 */
static int lambda_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs) {
    Value caps[INDY_MAX_ARGS];
    int n = cs->arg_count;
    for (int i = n - 1; i >= 0; i--) {
        char k = cs->arg_kind[i];
        if (k == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            caps[i] = v_long(lv);
        } else if (k == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            caps[i] = v_double(dv);
        } else {
            if (f->sp < 1) return -1;
            caps[i] = f->stack[--f->sp];
        }
    }
    LoadedClass *lc = cs->lambda_class;
    if (!lc) return -1;
    if (cs->lambda_bound_receiver && n > 0 && caps[0].kind == VAL_NULL) {
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"),
                                  f->pc);
    }
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    int base = instance_base(vm, lc);
    for (int i = 0; i < n; i++) {
        char fname[32];
        snprintf(fname, sizeof(fname), "arg$%d", i);
        int fi = find_field_index(&lc->cf, fname);
        if (fi < 0) {
            fprintf(stderr, "csgv: missing lambda capture field %s\n", fname);
            return -1;
        }
        int si = base + instance_slot_index(&lc->cf, fi);
        if (si < 0 || si >= o->slot_count) return -1;
        char k = cs->arg_kind[i];
        if (k == 'J') {
            o->slots[si].kind = VAL_LONG;
            o->slots[si].ldata = caps[i].ldata;
            o->slots[si + 1].kind = VAL_TOP;
            o->slots[si + 1].data = 0;
        } else if (k == 'D') {
            o->slots[si].kind = VAL_DOUBLE;
            o->slots[si].ddata = caps[i].ddata;
            o->slots[si + 1].kind = VAL_TOP;
            o->slots[si + 1].data = 0;
        } else if (k == 'F') {
            o->slots[si].kind = VAL_FLOAT;
            o->slots[si].fdata = caps[i].fdata;
        } else if (k == 'L' || k == '[') {
            o->slots[si].kind = caps[i].kind;
            o->slots[si].data = caps[i].data;
        } else {
            o->slots[si].kind = VAL_INT;
            o->slots[si].data = caps[i].data;
        }
    }
    f->stack[f->sp++] = v_ref(h);
    return 0;
}

/* 解析一次并缓存：JPMS 的链接语义是「每个常量池项一次引导调用」 */
int indy_link(Vm *vm, LoadedClass *lc, uint16_t cp_index,
                     struct CsgCallSite **out) {
    if (!lc) return -1;
    ClassFile *cf = &lc->cf;
    if (!lc->call_sites) {
        lc->call_sites = calloc(cf->cp_count ? cf->cp_count : 1,
                                sizeof(struct CsgCallSite));
        if (!lc->call_sites) {
            fprintf(stderr, "csgv: out of memory\n");
            return -1;
        }
    }
    struct CsgCallSite *cs = &lc->call_sites[cp_index];
    if (cs->state == INDY_LINK_OK) {
        *out = cs;
        return 0;
    }
    if (cs->state == INDY_LINK_BAD) return -1;
    cs->state = INDY_LINK_BAD; /* 链接失败不再重试，避免重复报错 */

    if (cp_index == 0 || cp_index >= cf->cp_count) return -1;
    CpEntry *e = &cf->cp[cp_index];
    if (e->tag != 18) {
        fprintf(stderr, "csgv: invokedynamic: bad constant pool entry\n");
        return -1;
    }
    uint16_t nat = e->u.ref.name_and_type_index;
    if (nat == 0 || nat >= cf->cp_count || cf->cp[nat].tag != 12) {
        fprintf(stderr, "csgv: invokedynamic: bad name and type entry\n");
        return -1;
    }
    const char *name = cf_utf8(cf, cf->cp[nat].u.nat.name_index);
    const char *desc = cf_utf8(cf, cf->cp[nat].u.nat.desc_index);
    if (!desc) {
        fprintf(stderr, "csgv: invokedynamic: bad descriptor\n");
        return -1;
    }

    const BootstrapMethod *bsm = cf_bootstrap(cf, e->u.ref.class_index);
    if (!bsm) {
        fprintf(stderr, "csgv: invokedynamic: missing BootstrapMethods entry %u\n",
                e->u.ref.class_index);
        return -1;
    }
    uint8_t handle_kind = 0;
    uint16_t handle_ref = 0;
    if (cf_method_handle(cf, bsm->method_ref, &handle_kind, &handle_ref) != 0) {
        fprintf(stderr, "csgv: invokedynamic: bad bootstrap method handle\n");
        return -1;
    }
    if (handle_kind != 6 /* REF_invokeStatic */) {
        fprintf(stderr, "csgv: invokedynamic: bootstrap must be static (kind %u)\n",
                handle_kind);
        return -1;
    }
    const char *bdesc = NULL;
    const char *bname = ref_full(cf, handle_ref, &bdesc);
    const char *bowner = cf_ref_class_name(cf, handle_ref);
    (void)bdesc;
    if (!bname || !bowner) {
        fprintf(stderr, "csgv: invokedynamic: bad bootstrap method reference\n");
        return -1;
    }

    if (strcmp(bowner, "java/lang/invoke/StringConcatFactory") == 0 &&
        (strcmp(bname, "makeConcatWithConstants") == 0 ||
         strcmp(bname, "makeConcat") == 0)) {
        if (link_concat(cf, cs, desc, bsm, bname) != 0) return -1;
        cs->state = INDY_LINK_OK;
        *out = cs;
        return 0;
    }
    if (strcmp(bowner, "java/lang/invoke/LambdaMetafactory") == 0) {
        if (strcmp(bname, "metafactory") != 0 && strcmp(bname, "altMetafactory") != 0) {
            fprintf(stderr, "csgv: unsupported LambdaMetafactory method %s\n", bname);
            return -1;
        }
        if (link_lambda(vm, cf, cs, name, desc, bsm, bname) != 0) return -1;
        cs->state = INDY_LINK_OK;
        *out = cs;
        return 0;
    }
    if (strcmp(bowner, "java/lang/runtime/ObjectMethods") == 0 &&
        strcmp(bname, "bootstrap") == 0) {
        if (link_record(cf, cs, name, desc, bsm) != 0) return -1;
        cs->state = INDY_LINK_OK;
        *out = cs;
        return 0;
    }
    fprintf(stderr, "csgv: unsupported bootstrap method %s.%s (invokedynamic %s)\n",
            bowner, bname, name ? name : "?");
    return -1;
}

/* 执行已链接的调用点：拼接出 String 并压栈 */
int indy_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs) {
    if (cs->kind == INDY_KIND_LAMBDA) return lambda_invoke(vm, f, cs);
    if (cs->kind == INDY_KIND_RECORD) return record_invoke(vm, f, cs);
    int argc = cs->arg_count;
    Value argv[INDY_MAX_ARGS];
    for (int i = argc - 1; i >= 0; i--) {
        char k = cs->arg_kind[i];
        if (k == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            argv[i] = v_long(lv);
        } else if (k == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            argv[i] = v_double(dv);
        } else {
            if (f->sp < 1) return -1;
            argv[i] = f->stack[--f->sp];
        }
    }

    Buffer out;
    buf_init(&out);
    if (cs->kind == INDY_KIND_CONCAT) {
        for (int i = 0; i < argc; i++) {
            if (append_value(vm, &out, &argv[i], cs->arg_kind[i]) != 0) {
                buf_free(&out);
                return -1;
            }
        }
    } else {
        int arg = 0;
        int konst = 0;
        for (uint16_t i = 0; i < cs->recipe_len; i++) {
            unsigned char b = (unsigned char)cs->recipe[i];
            if (b == 0x01) {
                if (arg >= argc ||
                    append_value(vm, &out, &argv[arg], cs->arg_kind[arg]) != 0) {
                    buf_free(&out);
                    return -1;
                }
                arg++;
            } else if (b == 0x02) {
                if (konst >= cs->kconst_count) {
                    buf_free(&out);
                    return -1;
                }
                const char *s = cs->kconst[konst] ? cs->kconst[konst] : "";
                konst++;
                buf_bytes(&out, (const uint8_t *)s, strlen(s));
            } else {
                buf_u1(&out, b);
            }
        }
    }

    int h = heap_new_string(vm, out.data ? (const char *)out.data : "", out.len);
    buf_free(&out);
    if (h < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(h);
    return 0;
}

/* ===== ObjectMethods.bootstrap：record 的 equals/hashCode/toString 运行时实现 ===== */

static int record_value_hash(Vm *vm, Value v, int32_t *out) {
    *out = 0;
    if (v.kind == VAL_NULL) return 0;
    if (v.kind == VAL_INT) { *out = v.data; return 0; }
    if (v.kind == VAL_LONG) { *out = (int32_t)(v.ldata ^ ((uint64_t)v.ldata >> 32)); return 0; }
    if (v.kind != VAL_REF) return 0;
    Obj *o = heap_get(vm, v.data);
    if (!o) return 0;
    if (string_is_object(o)) {
        const char *s = o->text ? o->text : string_text_slow(vm, o);
        uint32_t h = 0;
        if (s) for (const unsigned char *p = (const unsigned char *)s; *p; p++) h = 31u * h + *p;
        *out = (int32_t)h;
        return 0;
    }
    if (o->kind == OBJ_INSTANCE && o->inst_class) {
        const MethodInfo *m = NULL;
        LoadedClass *decl = find_concrete_method(vm, o->inst_class, "hashCode", "()I", &m);
        if (decl && m && decl->name && strcmp(decl->name, "java/lang/Object") != 0) {
            Value rv; memset(&rv, 0, sizeof(rv));
            if (invoke_method_sync(vm, decl, m, v.data, NULL, 0, &rv) == 0 && rv.kind == VAL_INT) {
                *out = rv.data;
                return 0;
            }
        }
    }
    *out = (int32_t)(v.data + 1);
    return 0;
}

static int record_value_equals(Vm *vm, Value a, Value b, int *out) {
    *out = 0;
    if (a.kind == VAL_NULL || b.kind == VAL_NULL) {
        *out = (a.kind == VAL_NULL && b.kind == VAL_NULL);
        return 0;
    }
    if (a.kind == VAL_REF && b.kind == VAL_REF && a.data == b.data) { *out = 1; return 0; }
    if (a.kind == VAL_INT && b.kind == VAL_INT) { *out = (a.data == b.data); return 0; }
    if (a.kind == VAL_REF && b.kind == VAL_REF) {
        Obj *ao = heap_get(vm, a.data);
        Obj *bo = heap_get(vm, b.data);
        if (ao && bo && string_is_object(ao) && string_is_object(bo)) {
            const char *x = ao->text ? ao->text : string_text_slow(vm, ao);
            const char *y = bo->text ? bo->text : string_text_slow(vm, bo);
            *out = (x && y && strcmp(x, y) == 0);
            return 0;
        }
        if (ao && bo && ao->kind == OBJ_CLASS && bo->kind == OBJ_CLASS) {
            *out = (ao->text && bo->text && strcmp(ao->text, bo->text) == 0);
            return 0;
        }
        if (ao && ao->kind == OBJ_INSTANCE && ao->inst_class) {
            const MethodInfo *m = NULL;
            LoadedClass *decl = find_concrete_method(vm, ao->inst_class, "equals", "(Ljava/lang/Object;)Z", &m);
            if (decl && m && decl->name && strcmp(decl->name, "java/lang/Object") != 0) {
                Value rv; memset(&rv, 0, sizeof(rv));
                Value arg = b;
                if (invoke_method_sync(vm, decl, m, a.data, &arg, 1, &rv) == 0 && rv.kind == VAL_INT) {
                    *out = rv.data != 0;
                    return 0;
                }
            }
        }
    }
    return 0;
}

static int record_value_to_buf(Vm *vm, Value v, Buffer *out) {
    char tmp[300];
    if (v.kind == VAL_NULL) { buf_bytes(out, (const uint8_t *)"null", 4); return 0; }
    if (v.kind == VAL_INT) { int n = snprintf(tmp, sizeof(tmp), "%d", v.data); buf_bytes(out, (const uint8_t *)tmp, (size_t)n); return 0; }
    if (v.kind == VAL_LONG) { int n = snprintf(tmp, sizeof(tmp), "%" PRId64, v.ldata); buf_bytes(out, (const uint8_t *)tmp, (size_t)n); return 0; }
    if (v.kind == VAL_REF) {
        Obj *o = heap_get(vm, v.data);
        if (!o) { buf_bytes(out, (const uint8_t *)"null", 4); return 0; }
        if (string_is_object(o)) {
            const char *s = o->text ? o->text : string_text_slow(vm, o);
            if (s) buf_bytes(out, (const uint8_t *)s, strlen(s));
            return 0;
        }
        if (o->kind == OBJ_CLASS && o->text) {
            buf_bytes(out, (const uint8_t *)"class ", 6);
            const char *s = o->text;
            for (const char *q = s; *q; q++) { char c = (*q == '/') ? '.' : *q; buf_u1(out, (uint8_t)c); }
            return 0;
        }
        if (o->kind == OBJ_INSTANCE && o->inst_class) {
            const MethodInfo *m = NULL;
            LoadedClass *decl = find_concrete_method(vm, o->inst_class, "toString", "()Ljava/lang/String;", &m);
            if (decl && m && decl->name && strcmp(decl->name, "java/lang/Object") != 0) {
                Value rv; memset(&rv, 0, sizeof(rv));
                if (invoke_method_sync(vm, decl, m, v.data, NULL, 0, &rv) == 0) {
                    const char *s = value_as_string(vm, &rv);
                    if (s) { buf_bytes(out, (const uint8_t *)s, strlen(s)); return 0; }
                }
            }
            int n = snprintf(tmp, sizeof(tmp), "%s@%x", o->inst_class->name, (unsigned)v.data);
            buf_bytes(out, (const uint8_t *)tmp, (size_t)n);
            return 0;
        }
    }
    buf_bytes(out, (const uint8_t *)"null", 4);
    return 0;
}

static int record_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs) {
    int argc = cs->arg_count;
    Value argv[INDY_MAX_ARGS];
    for (int i = argc - 1; i >= 0; i--) {
        char k = cs->arg_kind[i];
        if (k == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            argv[i] = v_long(lv);
        } else if (k == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            argv[i] = v_double(dv);
        } else {
            if (f->sp < 1) return -1;
            argv[i] = f->stack[--f->sp];
        }
    }
    if (argc < 1 || argv[0].kind != VAL_REF) return -1;
    Obj *self = heap_get(vm, argv[0].data);
    if (!self) return -1;
    const char *names = cs->recipe ? cs->recipe : "";
    if (cs->rec_op == 1) {
        int32_t h = 1;
        const char *p = names;
        while (*p) {
            const char *semi = strchr(p, ';');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (len > 0) {
                char fn[160];
                if (len >= sizeof(fn)) len = sizeof(fn) - 1;
                memcpy(fn, p, len); fn[len] = 0;
                Value fv = obj_field_value_any(vm, self, fn);
                int32_t fh = 0;
                if (fv.kind != VAL_NULL) record_value_hash(vm, fv, &fh);
                h = 31 * h + fh;
            }
            if (!semi) break;
            p = semi + 1;
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(h);
        return 0;
    }
    if (cs->rec_op == 2) {
        int eq = 0;
        if (argc >= 2) {
            Value other = argv[1];
            if (other.kind == VAL_REF && other.data == argv[0].data) eq = 1;
            else if (other.kind == VAL_REF) {
                Obj *oo = heap_get(vm, other.data);
                if (oo && oo->kind == OBJ_INSTANCE && oo->inst_class && oo->inst_class == self->inst_class) {
                    eq = 1;
                    const char *p = names;
                    while (*p && eq) {
                        const char *semi = strchr(p, ';');
                        size_t len = semi ? (size_t)(semi - p) : strlen(p);
                        if (len > 0) {
                            char fn[160];
                            if (len >= sizeof(fn)) len = sizeof(fn) - 1;
                            memcpy(fn, p, len); fn[len] = 0;
                            Value av = obj_field_value_any(vm, self, fn);
                            Value bv = obj_field_value_any(vm, oo, fn);
                            int ce = 0;
                            record_value_equals(vm, av, bv, &ce);
                            if (!ce) eq = 0;
                        }
                        if (!semi) break;
                        p = semi + 1;
                    }
                }
            }
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(eq);
        return 0;
    }
    if (cs->rec_op == 3) {
        Buffer out;
        buf_init(&out);
        const char *cn = (cs->kconst_count > 0 && cs->kconst[0]) ? cs->kconst[0] : "";
        const char *slash = strrchr(cn, '/');
        const char *sn = slash ? slash + 1 : cn;
        buf_bytes(&out, (const uint8_t *)sn, strlen(sn));
        buf_u1(&out, '[');
        int first = 1;
        const char *p = names;
        while (*p) {
            const char *semi = strchr(p, ';');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (len > 0) {
                char fn[160];
                if (len >= sizeof(fn)) len = sizeof(fn) - 1;
                memcpy(fn, p, len); fn[len] = 0;
                if (!first) buf_bytes(&out, (const uint8_t *)", ", 2);
                first = 0;
                buf_bytes(&out, (const uint8_t *)fn, len);
                buf_u1(&out, '=');
                Value fv = obj_field_value_any(vm, self, fn);
                record_value_to_buf(vm, fv, &out);
            }
            if (!semi) break;
            p = semi + 1;
        }
        buf_u1(&out, ']');
        int h = heap_new_string(vm, out.data ? (const char *)out.data : "", out.len);
        buf_free(&out);
        if (h < 0) return -1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(h);
        return 0;
    }
    return -1;
}

