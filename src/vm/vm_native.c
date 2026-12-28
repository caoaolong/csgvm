#include "vm_internal.h"

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#else
#include <unistd.h>
#endif

/* ==================== 原生方法（ACC_NATIVE，JVMS 2.6 / 4.6） ====================

   native 方法在 class 文件里只有方法头、没有 Code 属性：实现必须由执行引擎提供。
   csgv 用一张按 (owner, name, desc) 查的注册表代替 JNI——没有 System.loadLibrary，
   也不加载外部库；表里查不到的 native 方法直接报错（不要静默当成空方法）。

   分派约定：调用点把接收者与实参留在调用者的操作数栈上（与普通调用一致），
   原生实现自己按描述符把它们弹掉。S2 里的 native 方法全是 void，不压返回值。 */

typedef int (*NativeFn)(Vm *vm, Frame *f, LoadedClass *decl,
                        const MethodInfo *m, int argc, uint32_t call_pc);

typedef struct {
    const char *owner;
    const char *name;
    const char *desc;
    NativeFn fn;
    int is_static;
} NativeEntry;

int vm_system_classloader_handle(Vm *vm) {
    if (!vm) return -1;
    if (vm->system_classloader_h < 0)
        vm->system_classloader_h = alloc_fake_instance(vm, "java/lang/ClassLoader");
    return vm->system_classloader_h;
}

/* 取某个 Class 对象对应的 ClassLoader Java 句柄：
   - defineClass1 动态定义的类返回其定义者 ClassLoader 实例（身份稳定，可做 == 比较）；
   - 其余类统一返回缓存的默认应用 ClassLoader 句柄，避免每次 getClassLoader 都新建对象。 */
int class_obj_classloader_handle(Vm *vm, Value recv) {
    if (recv.kind == VAL_REF) {
        Obj *co = heap_get(vm, recv.data);
        if (co && co->kind == OBJ_CLASS && co->text) {
            LoadedClass *lc = cl_find_any(vm->loader, co->text);
            if (lc && lc->classloader_handle >= 0) return lc->classloader_handle;
        }
    }
    return vm_system_classloader_handle(vm);
}

static int native_class_get_classloader0(Vm *vm, Frame *f, LoadedClass *decl,
                                          const MethodInfo *m, int argc,
                                          uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    int lh = class_obj_classloader_handle(vm, recv);
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
    return 0;
}

static int native_class_desired_assertion_status0(Vm *vm, Frame *f,
                                                   LoadedClass *decl,
                                                   const MethodInfo *m,
                                                   int argc, uint32_t call_pc) {
    (void)vm; (void)decl; (void)m; (void)call_pc;
    if (argc != 1 || f->sp < 1) return -1;
    f->sp--;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(0);
    return 0;
}

static int native_object_getclass(Vm *vm, Frame *f, LoadedClass *decl,
                                   const MethodInfo *m, int argc,
                                   uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    Obj *o = recv.kind == VAL_REF ? heap_get(vm, recv.data) : NULL;
    if (!o) return -1;
    const char *name = NULL;
    char abuf[256];
    if (o->kind == OBJ_INSTANCE && o->inst_class) name = o->inst_class->name;
    else if (o->kind == OBJ_STRING) name = "java/lang/String";
    else if (o->kind == OBJ_CLASS) name = "java/lang/Class";
    else if (o->kind == OBJ_METHOD_TYPE) name = "java/lang/invoke/MethodType";
    else if (o->kind == OBJ_METHOD_HANDLE) name = "java/lang/invoke/MethodHandle";
    else if (o->kind == OBJ_LOOKUP) name = "java/lang/invoke/MethodHandles$Lookup";
    else if (o->kind == OBJ_VAR_HANDLE) name = "java/lang/invoke/VarHandle";
    else if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind))
        name = obj_array_binary_name(o, abuf, sizeof(abuf));
    if (!name) return -1;
    int ch = intern_class_obj(vm, name);
    if (ch < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(ch);
    return 0;
}

int object_clone(Vm *vm, Value recv);

static int native_object_clone(Vm *vm, Frame *f, LoadedClass *decl,
                               const MethodInfo *m, int argc,
                               uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    int ch = object_clone(vm, recv);
    if (ch < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(ch);
    return 0;
}

static int native_object_hashcode(Vm *vm, Frame *f, LoadedClass *decl,
                                  const MethodInfo *m, int argc,
                                  uint32_t call_pc) {
    (void)vm; (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(recv.kind == VAL_REF ? (int32_t)(recv.data + 1) : 0);
    return 0;
}

typedef struct { int h; uint8_t *data; size_t len; size_t pos; int used; } FisEntry;
static FisEntry g_fis[64];

static FisEntry *fis_get(int h) {
    for (int i = 0; i < 64; i++) if (g_fis[i].used && g_fis[i].h == h) return &g_fis[i];
    return NULL;
}
static FisEntry *fis_slot(int h) {
    for (int i = 0; i < 64; i++) if (g_fis[i].used && g_fis[i].h == h) return &g_fis[i];
    for (int i = 0; i < 64; i++) if (!g_fis[i].used) { memset(&g_fis[i], 0, sizeof(g_fis[i])); g_fis[i].used = 1; g_fis[i].h = h; return &g_fis[i]; }
    return NULL;
}
static int native_vmm_get_version0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp >= f->stack_cap) return -1;
    int h = heap_new_string(vm, "17.0.20", 7);
    f->stack[f->sp++] = (h >= 0) ? v_ref(h) : v_null();
    return 0;
}

static int native_fis_open0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)decl; (void)m; (void)pc;
    if (argc != 1 || f->sp < 2) return -1;
    Value sv = f->stack[--f->sp];
    Value rv = f->stack[--f->sp];
    const char *path = (sv.kind == VAL_REF) ? value_as_string(vm, &sv) : NULL;
    if (!path && rv.kind == VAL_REF) {
        Obj *fo = heap_get(vm, rv.data);
        if (fo && fo->kind == OBJ_INSTANCE) {
            Value pv = obj_field_value_any(vm, fo, "path");
            if (pv.kind == VAL_REF) path = value_as_string(vm, &pv);
        }
    }
    if (getenv("CSG_DEBUG_FIS")) fprintf(stderr, "[fis-open] h=%d path=%s\\n", (int)rv.data, path ? path : "(null)");
    FILE *fp = path ? fopen(path, "rb") : NULL;
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return 0; }
    FisEntry *e = fis_slot((int)rv.data);
    if (!e) { fclose(fp); return 0; }
    e->data = malloc((size_t)sz + 1);
    if (!e->data) { fclose(fp); return 0; }
    e->len = fread(e->data, 1, (size_t)sz, fp);
    e->pos = 0;
    fclose(fp);
    return 0;
}
static int native_fis_read0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp < 1) return -1;
    Value rv = f->stack[--f->sp];
    FisEntry *e = fis_get((int)rv.data);
    int b = -1;
    if (e && e->pos < e->len) b = e->data[e->pos++];
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(b);
    return 0;
}
static int native_fis_readBytes(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)decl; (void)m; (void)pc;
    if (argc != 3 || f->sp < 4) return -1;
    Value lv = f->stack[--f->sp];
    Value ov = f->stack[--f->sp];
    Value av = f->stack[--f->sp];
    Value rv = f->stack[--f->sp];
    int len = (int)lv.data, off = (int)ov.data, n = -1;
    FisEntry *e = fis_get((int)rv.data);
    Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
    if (e && ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
        size_t avail = e->len - e->pos;
        if (len < 0) len = 0;
        if ((size_t)len > avail) len = (int)avail;
        if (off < 0) off = 0;
        if (off + len > ao->length) len = ao->length - off;
        if (len < 0) len = 0;
        for (int i = 0; i < len; i++) ao->ints[off + i] = e->data[e->pos++];
        n = (e->pos >= e->len && len == 0) ? -1 : len;
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(n);
    return 0;
}
static int native_fis_close(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp < 1) return -1;
    Value rv = f->stack[--f->sp];
    FisEntry *e = fis_get((int)rv.data);
    if (e) { free(e->data); memset(e, 0, sizeof(*e)); }
    return 0;
}
static int native_fis_available0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp < 1) return -1;
    Value rv = f->stack[--f->sp];
    FisEntry *e = fis_get((int)rv.data);
    int n = e ? (int)(e->len - e->pos) : 0;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(n);
    return 0;
}

int native_plain_socket(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                               int argc, uint32_t call_pc);

/* ClassLoader.defineClass1(loader, name, b, off, len, pd, source)：
   Tomcat 的 WebappClassLoaderBase.clearReferencesJdbc() 会把
   JdbcLeakPrevention.class 字节码动态 define 出来再反射调用，之前缺少该
   native 导致 defineClass1 返回 null，postDefineClass(null, pd) 抛 NPE。 */
static int native_classloader_defineclass1(Vm *vm, Frame *f, LoadedClass *decl,
                                           const MethodInfo *m, int argc,
                                           uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 7 || f->sp < 7) return -1;
    Value a[7];
    for (int i = 6; i >= 0; i--) a[i] = f->stack[--f->sp];

    const char *cname = (a[1].kind == VAL_REF) ? value_as_string(vm, &a[1]) : NULL;
    Obj *barr = (a[2].kind == VAL_REF) ? heap_get(vm, a[2].data) : NULL;
    int boff = 0, blen = 0;
    value_as_int(&a[3], &boff);
    value_as_int(&a[4], &blen);

    int ch = -1;
    if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints &&
        blen > 0 && boff >= 0 && boff + blen <= barr->length) {
        uint8_t *bydata = (uint8_t *)malloc((size_t)blen);
        if (!bydata) return -1;
        for (int i = 0; i < blen; i++)
            bydata[i] = (uint8_t)(barr->ints[boff + i] & 0xff);
        ClassFile ncf;
        memset(&ncf, 0, sizeof(ncf));
        int crr = cf_read(bydata, (size_t)blen, &ncf);
        free(bydata);
        if (crr == 0) {
            char nbuf[1024];
            nbuf[0] = 0;
            if (cname && cname[0]) {
                size_t ni = 0;
                for (const char *q = cname; *q && ni + 1 < sizeof(nbuf); q++)
                    nbuf[ni++] = (*q == '.') ? '/' : *q;
                nbuf[ni] = 0;
            }
            if (!nbuf[0]) {
                const char *cn = cf_class_name(&ncf);
                if (cn) snprintf(nbuf, sizeof(nbuf), "%s", cn);
            }
            if (nbuf[0]) {
                LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                if (!nlc) return -1;
                nlc->classloader_handle = (a[0].kind == VAL_REF) ? a[0].data : -1;
                ch = intern_class_obj(vm, nbuf);
            } else {
                cf_free(&ncf);
            }
        }
    }
    if (getenv("CSG_DEBUG_DEF"))
        fprintf(stderr, "[def1] name=%s off=%d len=%d -> h=%d\n",
                cname ? cname : "?", boff, blen, ch);
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = (ch >= 0) ? v_ref(ch) : v_null();
    return 0;
}

/* ---- java/lang/Double / java/lang/Float 的位模式转换 native ----
   真实 JDK17 里 doubleToRawLongBits / longBitsToDouble / floatToRawIntBits /
   intBitsToFloat 声明为 native（HotSpot 内联）。csgv 之前没有注册，调用落入
   lenient 桩恒返回 0，导致 FdLibm（pow/exp/log/cbrt/hypot）和所有依赖 IEEE
   位模式的算法（BigDecimal、BigInteger.sqrt 等）全部算成 0。 */
static int native_float_double_bits(Vm *vm, Frame *f, LoadedClass *decl,
                                    const MethodInfo *m, int argc,
                                    uint32_t call_pc) {
    (void)vm; (void)call_pc; (void)argc; /* 注意：native_invoke 传的 argc 是参数槽位数 */
    const char *name = cf_utf8(&decl->cf, m->name_index);
    if (!name) return -1;
    if (strcmp(name, "doubleToRawLongBits") == 0) {
        double d = 0.0;
        if (pop_double(f, &d) != 0) return -1;
        int64_t bits = 0;
        memcpy(&bits, &d, sizeof(bits));
        return push_long(f, bits);
    }
    if (strcmp(name, "longBitsToDouble") == 0) {
        int64_t bits = 0;
        if (pop_long(f, &bits) != 0) return -1;
        double d = 0.0;
        memcpy(&d, &bits, sizeof(d));
        return push_double(f, d);
    }
    if (strcmp(name, "floatToRawIntBits") == 0) {
        if (f->sp < 1) return -1;
        Value v = f->stack[--f->sp];
        float fv = (v.kind == VAL_FLOAT) ? v.fdata : 0.0f;
        int32_t bits = 0;
        memcpy(&bits, &fv, sizeof(bits));
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(bits);
        return 0;
    }
    if (strcmp(name, "intBitsToFloat") == 0) {
        if (f->sp < 1) return -1;
        int32_t bits = 0;
        if (value_as_int(&f->stack[--f->sp], &bits) != 0) return -1;
        float fv = 0.0f;
        memcpy(&fv, &bits, sizeof(fv));
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_float(fv);
        return 0;
    }
    return -1;
}

/* ---- java/lang/StrictMath 的 native 数学函数 ----
   真实 JDK17 里 StrictMath 的 sin/cos/tan/asin/acos/atan/log/log10/sqrt/
   IEEEremainder/atan2/sinh/cosh/tanh/expm1/log1p 都是 native（HotSpot 用
   intrinsic 实现，class 文件里没有 Code）。csgv 之前没有注册这些 native，
   落入 lenient 桩恒返回 0.0：BigInteger.sqrt() 拿到 0 → 除零，
   RSAKeyPairGenerator.<clinit> 的 BigInteger.TWO.pow(2047).sqrt() 因此抛
   ArithmeticException: BigInteger divide by zero。这里转发到 C math.h。 */
static int native_strictmath(Vm *vm, Frame *f, LoadedClass *decl,
                             const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)vm; (void)call_pc; (void)argc;
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!name || !desc) return -1;
    if (strcmp(desc, "(D)D") == 0) {
        double a = 0.0, r = 0.0;
        if (pop_double(f, &a) != 0) return -1;
        if (strcmp(name, "sqrt") == 0) r = sqrt(a);
        else if (strcmp(name, "sin") == 0) r = sin(a);
        else if (strcmp(name, "cos") == 0) r = cos(a);
        else if (strcmp(name, "tan") == 0) r = tan(a);
        else if (strcmp(name, "asin") == 0) r = asin(a);
        else if (strcmp(name, "acos") == 0) r = acos(a);
        else if (strcmp(name, "atan") == 0) r = atan(a);
        else if (strcmp(name, "log") == 0) r = log(a);
        else if (strcmp(name, "log10") == 0) r = log10(a);
        else if (strcmp(name, "sinh") == 0) r = sinh(a);
        else if (strcmp(name, "cosh") == 0) r = cosh(a);
        else if (strcmp(name, "tanh") == 0) r = tanh(a);
        else if (strcmp(name, "expm1") == 0) r = expm1(a);
        else if (strcmp(name, "log1p") == 0) r = log1p(a);
        else return -1;
        return push_double(f, r);
    }
    if (strcmp(desc, "(DD)D") == 0) {
        double b = 0.0, a = 0.0, r = 0.0;
        if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0) return -1;
        if (strcmp(name, "IEEEremainder") == 0) r = remainder(a, b);
        else if (strcmp(name, "atan2") == 0) r = atan2(a, b);
        else return -1;
        return push_double(f, r);
    }
    return -1;
}

/* ---- java/math 大数内核的原生加速 ----
   这些方法在 JDK 里是带 @IntrinsicCandidate 的普通 Java 方法，HotSpot 用 intrinsic 替换；
   纯解释执行时 RSA 2048 密钥生成（Spring Authorization Server 启动必经）要跑几十分钟。
   ensure_prepared 会给 BIGNUM_INTRINSICS 里的方法打上 ACC_NATIVE，调用点随之走注册表；
   C 实现逐行对齐 JDK17 源码语义，设 CSG_NO_INTRINSICS=1 可关闭以便对拍。 */
int reflect_new_array(Vm *vm, const char *cls_name, int32_t len);

static int32_t *bn_int_array(Vm *vm, Value v, int32_t *len_out) {
    if (v.kind != VAL_REF) return NULL;
    Obj *o = heap_get(vm, v.data);
    if (!o || o->kind != OBJ_INT_ARRAY || !o->ints) return NULL;
    if (len_out) *len_out = o->length;
    return o->ints;
}

static void bn_multiply_to_len(const int32_t *x, int xlen, const int32_t *y, int ylen, int32_t *z) {
    int xstart = xlen - 1;
    int ystart = ylen - 1;
    uint64_t carry = 0;
    for (int j = ystart, k = ystart + 1 + xstart; j >= 0; j--, k--) {
        uint64_t product = (uint64_t)(uint32_t)y[j] * (uint32_t)x[xstart] + carry;
        z[k] = (int32_t)product;
        carry = product >> 32;
    }
    z[xstart] = (int32_t)carry;
    for (int i = xstart - 1; i >= 0; i--) {
        carry = 0;
        for (int j = ystart, k = ystart + 1 + i; j >= 0; j--, k--) {
            uint64_t product = (uint64_t)(uint32_t)y[j] * (uint32_t)x[i] +
                               (uint32_t)z[k] + carry;
            z[k] = (int32_t)product;
            carry = product >> 32;
        }
        z[i] = (int32_t)carry;
    }
}

static int32_t bn_mul_add(int32_t *out, int32_t out_len, const int32_t *in, int offset, int len, int32_t k) {
    uint64_t k_long = (uint32_t)k;
    uint64_t carry = 0;
    offset = out_len - offset - 1;
    for (int j = len - 1; j >= 0; j--) {
        uint64_t product = (uint64_t)(uint32_t)in[j] * k_long + (uint32_t)out[offset] + carry;
        out[offset--] = (int32_t)product;
        carry = product >> 32;
    }
    return (int32_t)carry;
}

static int32_t bn_add_one(int32_t *a, int32_t a_len, int offset, int mlen, int32_t carry) {
    offset = a_len - 1 - mlen - offset;
    uint64_t t = (uint64_t)(uint32_t)a[offset] + (uint32_t)carry;
    a[offset] = (int32_t)t;
    if ((t >> 32) == 0) return 0;
    while (--mlen >= 0) {
        if (--offset < 0) return 1;
        a[offset] = (int32_t)((uint32_t)a[offset] + 1u);
        if (a[offset] != 0) return 0;
    }
    return 1;
}

static void bn_primitive_left_shift(int32_t *a, int len, int n) {
    if (len == 0 || n == 0) return;
    for (int i = 0; i < len - 1; i++)
        a[i] = (int32_t)(((uint32_t)a[i] << n) | ((uint32_t)a[i + 1] >> (32 - n)));
    a[len - 1] = (int32_t)((uint32_t)a[len - 1] << n);
}

static void bn_square_to_len(const int32_t *x, int len, int32_t *z, int32_t z_arr_len, int zlen) {
    int32_t last_low = 0;
    for (int j = 0, i = 0; j < len; j++) {
        uint64_t piece = (uint32_t)x[j];
        uint64_t product = piece * piece;
        z[i++] = (int32_t)(((uint32_t)last_low << 31) | (uint32_t)(product >> 33));
        z[i++] = (int32_t)(product >> 1);
        last_low = (int32_t)product;
    }
    for (int i = len, offset = 1; i > 0; i--, offset += 2) {
        int32_t t = x[i - 1];
        t = bn_mul_add(z, z_arr_len, x, offset, i - 1, t);
        bn_add_one(z, z_arr_len, offset - 1, i, t);
    }
    bn_primitive_left_shift(z, zlen, 1);
    z[zlen - 1] |= x[len - 1] & 1;
}

static int32_t bn_sub_n(int32_t *a, const int32_t *b, int len) {
    int64_t sum = 0;
    while (--len >= 0) {
        sum = (int64_t)(uint32_t)a[len] - (int64_t)(uint32_t)b[len] + (sum >> 32);
        a[len] = (int32_t)sum;
    }
    return (int32_t)(sum >> 32);
}

static int bn_cmp_to_len(const int32_t *a, const int32_t *b, int len) {
    for (int i = 0; i < len; i++) {
        uint32_t b1 = (uint32_t)a[i], b2 = (uint32_t)b[i];
        if (b1 < b2) return -1;
        if (b1 > b2) return 1;
    }
    return 0;
}

static void bn_mont_reduce(int32_t *n, int32_t n_len, const int32_t *mod, int mlen, int32_t inv) {
    int32_t c = 0;
    int len = mlen;
    int offset = 0;
    do {
        int32_t n_end = n[n_len - 1 - offset];
        int32_t carry = bn_mul_add(n, n_len, mod, offset, mlen, (int32_t)((uint32_t)inv * (uint32_t)n_end));
        c += bn_add_one(n, n_len, offset, mlen, carry);
        offset++;
    } while (--len > 0);
    while (c > 0) c += bn_sub_n(n, mod, mlen);
    while (bn_cmp_to_len(n, mod, mlen) >= 0) bn_sub_n(n, mod, mlen);
}

/* 取得或新建至少 need 长的 int[]（对齐 multiplyToLen/squareToLen 的 z 复用规则）。 */
static int bn_ensure_product(Vm *vm, Value cur, int need, Value *out) {
    int32_t cur_len = 0;
    if (bn_int_array(vm, cur, &cur_len) && cur_len >= need) {
        *out = cur;
        return 0;
    }
    int h = reflect_new_array(vm, "I", need);
    if (h < 0) return -1;
    *out = v_ref(h);
    return 0;
}

int native_bignum(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                         int argc, uint32_t call_pc) {
    const char *name = cf_utf8(&decl->cf, m->name_index);
    int has_recv = (m->access_flags & ACC_STATIC) == 0;
    int total = argc + (has_recv ? 1 : 0);
    if (!name || f->sp < total) return -1;
    Value *a = &f->stack[f->sp - argc];
    int32_t la = 0, lb = 0, lc = 0, ld = 0;

    if (strcmp(name, "implMultiplyToLen") == 0) {
        /* ([II[II[I)[I */
        int xlen = (int)a[1].data, ylen = (int)a[3].data;
        Value z;
        if (xlen <= 0 || ylen <= 0 || bn_ensure_product(vm, a[4], xlen + ylen, &z) != 0) goto bad;
        int32_t *x = bn_int_array(vm, a[0], &la), *y = bn_int_array(vm, a[2], &lb);
        int32_t *zp = bn_int_array(vm, z, &lc);
        if (!x || !y || !zp || xlen > la || ylen > lb) goto bad;
        bn_multiply_to_len(x, xlen, y, ylen, zp);
        f->sp -= total;
        f->stack[f->sp++] = z;
        return 0;
    }
    if (strcmp(name, "implSquareToLen") == 0) {
        /* ([II[II)[I：z 已由 squareToLen 按 2*len 分配 */
        int len = (int)a[1].data, zlen = (int)a[3].data;
        Value z = a[2];
        int32_t *x = bn_int_array(vm, a[0], &la), *zp = bn_int_array(vm, z, &lc);
        if (!x || !zp || len <= 0 || len > la || zlen != 2 * len || zlen > lc) goto bad;
        bn_square_to_len(x, len, zp, lc, zlen);
        f->sp -= total;
        f->stack[f->sp++] = z;
        return 0;
    }
    if (strcmp(name, "implMulAdd") == 0) {
        /* ([I[IIII)I */
        int offset = (int)a[2].data, len = (int)a[3].data;
        int32_t *out = bn_int_array(vm, a[0], &la), *in = bn_int_array(vm, a[1], &lb);
        if (!out || !in || len < 0 || len > lb || offset < 0 || offset > la - 1 || len > la - offset) goto bad;
        int32_t r = bn_mul_add(out, la, in, offset, len, (int32_t)a[4].data);
        f->sp -= total;
        f->stack[f->sp++] = v_int(r);
        return 0;
    }
    if (strcmp(name, "addOne") == 0) {
        /* ([IIII)I */
        int offset = (int)a[1].data, mlen = (int)a[2].data;
        int32_t *arr = bn_int_array(vm, a[0], &la);
        if (!arr || mlen < 0 || la - 1 - mlen - offset < 0 || la - 1 - mlen - offset >= la) goto bad;
        int32_t r = bn_add_one(arr, la, offset, mlen, (int32_t)a[3].data);
        f->sp -= total;
        f->stack[f->sp++] = v_int(r);
        return 0;
    }
    if (strcmp(name, "shiftLeftImplWorker") == 0) {
        /* ([I[IIII)V */
        int new_idx = (int)a[2].data, shift = (int)a[3].data, iter = (int)a[4].data;
        int32_t *dst = bn_int_array(vm, a[0], &la), *src = bn_int_array(vm, a[1], &lb);
        if (!dst || !src || iter < 0 || new_idx < 0 || new_idx + iter > la || iter + 1 > lb) {
            if (iter > 0) goto bad;
            f->sp -= total;
            return 0;
        }
        uint32_t sl = (uint32_t)shift & 31u, sr = (uint32_t)(32 - shift) & 31u;
        for (int i = 0; i < iter; i++)
            dst[new_idx + i] = (int32_t)(((uint32_t)src[i] << sl) | ((uint32_t)src[i + 1] >> sr));
        f->sp -= total;
        return 0;
    }
    if (strcmp(name, "implMontgomeryMultiply") == 0 || strcmp(name, "implMontgomerySquare") == 0) {
        /* ([I[I[IIJ[I)[I 与 ([I[IIJ[I)[I；long 占两个槽 */
        int sq = name[14] == 'S';
        Value av = a[0], bv = sq ? a[0] : a[1], nv = sq ? a[1] : a[2];
        int len = (int)(sq ? a[2] : a[3]).data;
        int32_t inv = (int32_t)(sq ? a[3] : a[4]).ldata;
        Value prod;
        if (len <= 0 || bn_ensure_product(vm, sq ? a[5] : a[6], 2 * len, &prod) != 0) goto bad;
        int32_t *ap = bn_int_array(vm, av, &la), *bp = bn_int_array(vm, bv, &lb);
        int32_t *np = bn_int_array(vm, nv, &lc), *pp = bn_int_array(vm, prod, &ld);
        if (!ap || !bp || !np || !pp || len > la || len > lb || len > lc) goto bad;
        if (sq) {
            bn_square_to_len(ap, len, pp, ld, 2 * len);
        } else {
            bn_multiply_to_len(ap, len, bp, len, pp);
        }
        bn_mont_reduce(pp, ld, np, len, inv);
        f->sp -= total;
        f->stack[f->sp++] = prod;
        return 0;
    }
    if (strcmp(name, "mulsub") == 0) {
        /* MutableBigInteger.mulsub([I[IIII)I，实例方法但不读 this */
        int x = (int)a[2].data, len = (int)a[3].data, offset = (int)a[4].data;
        int32_t *q = bn_int_array(vm, a[0], &la), *arr = bn_int_array(vm, a[1], &lb);
        if (!q || !arr || len < 0 || len > lb || (len > 0 && (offset + 1 < 0 || offset + len >= la))) goto bad;
        uint64_t x_long = (uint32_t)x;
        uint64_t carry = 0;
        offset += len;
        for (int j = len - 1; j >= 0; j--) {
            uint64_t product = (uint64_t)(uint32_t)arr[j] * x_long + carry;
            uint64_t difference = (uint64_t)(int64_t)q[offset] - product;
            q[offset--] = (int32_t)difference;
            carry = (product >> 32) +
                    (((uint64_t)(uint32_t)difference > (uint64_t)(uint32_t)~(uint32_t)product) ? 1 : 0);
        }
        f->sp -= total;
        f->stack[f->sp++] = v_int((int32_t)carry);
        return 0;
    }
    return -1;

bad:
    f->sp -= total;
    return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), call_pc);
}

/* sun/security/provider/NativeSeedGenerator.nativeGenerateSeed([B)Z：Windows JDK 走 CryptoAPI。
   未注册时 lenient 桩恒返回 false，SeedGenerator 退回 ThreadedSeedGenerator 自旋采熵。 */
static int native_seed_generate(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                                int argc, uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 1 || f->sp < 1) return -1;
    Value bv = f->stack[--f->sp];
    Obj *o = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
    int ok = 0;
    if (o && o->kind == OBJ_BYTE_ARRAY && o->ints && o->length >= 0) {
        unsigned char *buf = malloc((size_t)(o->length > 0 ? o->length : 1));
        if (buf) {
#if defined(_WIN32) || defined(__CYGWIN__)
            typedef BOOLEAN (WINAPI *RtlGenRandomFn)(PVOID, ULONG);
            static RtlGenRandomFn s_gen = NULL;
            if (!s_gen) {
                HMODULE h = LoadLibraryA("advapi32.dll");
                if (h) s_gen = (RtlGenRandomFn)(void *)GetProcAddress(h, "SystemFunction036");
            }
            ok = s_gen && s_gen(buf, (ULONG)o->length);
#else
            FILE *fp = fopen("/dev/urandom", "rb");
            if (fp) {
                ok = fread(buf, 1, (size_t)o->length, fp) == (size_t)o->length;
                fclose(fp);
            }
#endif
            if (ok)
                for (int32_t i = 0; i < o->length; i++) o->ints[i] = (int32_t)(int8_t)buf[i];
            free(buf);
        }
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(ok ? 1 : 0);
    return 0;
}

/* sun/net/dns/ResolverConfigurationImpl.notifyAddrChange0()I
   真实 JDK 在 Windows 上阻塞等待网卡地址变化；csgv 不实现该等待：
   直接返回 1（地址已变化 / 无监听能力），AddressChangeListener 线程随即退出，
   避免空转占住全局 VM 锁导致其它线程（Netty 定时器等）饿死。 */
static int native_notify_addr_change(Vm *vm, Frame *f, LoadedClass *decl,
                                     const MethodInfo *m, int argc,
                                     uint32_t call_pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)call_pc;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(1);
    return 0;
}

static int native_runtime_info(Vm *vm, Frame *f, LoadedClass *decl,
                               const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)vm; (void)argc; (void)call_pc;
    if (f->sp < 1) return -1;
    f->sp--; /* Runtime this */
    const char *mn = (decl && m) ? cf_utf8(&decl->cf, m->name_index) : "";
    if (!mn) return -1;
    if (strcmp(mn, "availableProcessors") == 0) {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(4);
        return 0;
    }
    if (strcmp(mn, "maxMemory") == 0) return push_long(f, 2147483648LL);
    if (strcmp(mn, "totalMemory") == 0) return push_long(f, 536870912LL);
    if (strcmp(mn, "freeMemory") == 0) return push_long(f, 268435456LL);
    if (strcmp(mn, "gc") == 0) return 0;
    return -1;
}

static const NativeEntry NATIVES[] = {
    {"java/lang/Runtime", "availableProcessors", "()I", native_runtime_info, 0},
    {"java/lang/Runtime", "maxMemory", "()J", native_runtime_info, 0},
    {"java/lang/Runtime", "totalMemory", "()J", native_runtime_info, 0},
    {"java/lang/Runtime", "freeMemory", "()J", native_runtime_info, 0},
    {"java/lang/Runtime", "gc", "()V", native_runtime_info, 0},
    {"java/math/BigInteger", "implMultiplyToLen", "([II[II[I)[I", native_bignum, 1},
    {"java/math/BigInteger", "implSquareToLen", "([II[II)[I", native_bignum, 1},
    {"java/math/BigInteger", "implMulAdd", "([I[IIII)I", native_bignum, 1},
    {"java/math/BigInteger", "addOne", "([IIII)I", native_bignum, 1},
    {"java/math/BigInteger", "shiftLeftImplWorker", "([I[IIII)V", native_bignum, 1},
    {"java/math/BigInteger", "implMontgomeryMultiply", "([I[I[IIJ[I)[I", native_bignum, 1},
    {"java/math/BigInteger", "implMontgomerySquare", "([I[IIJ[I)[I", native_bignum, 1},
    {"java/math/MutableBigInteger", "mulsub", "([I[IIII)I", native_bignum, 0},
    {"sun/security/provider/NativeSeedGenerator", "nativeGenerateSeed", "([B)Z", native_seed_generate, 1},
    {"sun/net/dns/ResolverConfigurationImpl", "notifyAddrChange0", "()I", native_notify_addr_change, 1},
    {"java/lang/Double", "doubleToRawLongBits", "(D)J", native_float_double_bits, 1},
    {"java/lang/Double", "longBitsToDouble", "(J)D", native_float_double_bits, 1},
    {"java/lang/Float", "floatToRawIntBits", "(F)I", native_float_double_bits, 1},
    {"java/lang/Float", "intBitsToFloat", "(I)F", native_float_double_bits, 1},
    {"java/lang/StrictMath", "sin", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "cos", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "tan", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "asin", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "acos", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "atan", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "log", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "log10", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "sqrt", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "sinh", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "cosh", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "tanh", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "expm1", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "log1p", "(D)D", native_strictmath, 1},
    {"java/lang/StrictMath", "IEEEremainder", "(DD)D", native_strictmath, 1},
    {"java/lang/StrictMath", "atan2", "(DD)D", native_strictmath, 1},
    {"java/net/PlainSocketImpl", "initIDs", "()V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "socket0", "(Z)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "bind0", "(ILjava/net/InetAddress;IZ)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "connect0", "(ILjava/net/InetAddress;I)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "waitForConnect", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "localPort0", "(I)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "localAddress", "(ILjava/net/InetAddressContainer;)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "listen0", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "accept0", "(I[Ljava/net/InetSocketAddress;)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "waitForNewConnection", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "available0", "(I)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "close0", "(I)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "shutdown0", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "setIntOption", "(III)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "setSoTimeout0", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "getIntOption", "(II)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "sendOOB", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "configureBlocking", "(IZ)V", native_plain_socket, 1},
    {"java/net/SocketInputStream", "socketRead0", "(Ljava/io/FileDescriptor;[BIII)I", native_plain_socket},
    {"java/net/SocketOutputStream", "socketWrite0", "(Ljava/io/FileDescriptor;[BII)V", native_plain_socket},
    {"sun/nio/ch/Net", "isIPv6Available0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "isReusePortAvailable0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "isExclusiveBindAvailable", "()I", native_plain_socket, 1},
    {"sun/nio/ch/Net", "shouldShutdownWriteBeforeClose0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "shouldSetBothIPv4AndIPv6Options0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "socket0", "(ZZZZ)I", native_plain_socket, 1},
    {"sun/nio/ch/Net", "connect0", "(ZLjava/io/FileDescriptor;Ljava/net/InetAddress;I)I", native_plain_socket, 1},    {"java/lang/Object", "getClass", "()Ljava/lang/Class;", native_object_getclass},
    {"java/lang/Object", "hashCode", "()I", native_object_hashcode},
    {"java/lang/Object", "clone", "()Ljava/lang/Object;", native_object_clone},
    {"java/lang/String", "length", "()I", native_string_length},
    {"java/lang/String", "getBytes", "()[B", native_string_get_bytes},
    {"java/lang/String", "getBytes", "(Ljava/lang/String;)[B", native_string_get_bytes},
    {"java/lang/String", "getBytes", "(Ljava/nio/charset/Charset;)[B", native_string_get_bytes},
    {"java/lang/String", "intern", "()Ljava/lang/String;", native_string_intern},
    {"java/lang/String", "equals", "(Ljava/lang/Object;)Z", native_string_equals},
    {"java/lang/String", "hashCode", "()I", native_string_hash_code},
    {"java/lang/String", "charAt", "(I)C", native_string_char_at},
    {"java/lang/String", "substring", "(I)Ljava/lang/String;",
     native_string_substring},
    {"java/lang/String", "substring", "(II)Ljava/lang/String;",
     native_string_substring_range},
    {"java/lang/String", "indexOf", "(I)I", native_string_index_of},
    {"java/lang/String", "indexOf", "(II)I", native_string_index_of_from},
    {"java/lang/String", "concat",
     "(Ljava/lang/String;)Ljava/lang/String;", native_string_concat},
    {"java/lang/Class", "getClassLoader0", "()Ljava/lang/ClassLoader;",
     native_class_get_classloader0},
    {"java/lang/ClassLoader", "defineClass1",
     "(Ljava/lang/ClassLoader;Ljava/lang/String;[BIILjava/security/ProtectionDomain;Ljava/lang/String;)Ljava/lang/Class;",
     native_classloader_defineclass1, 1},
    {"java/lang/Class", "desiredAssertionStatus0", "(Ljava/lang/Class;)Z",
     native_class_desired_assertion_status0, 1},
    {"java/io/PrintStream", "write", "([BII)V", native_printstream},
    {"java/io/PrintStream", "write", "(I)V", native_printstream},
    {"java/io/PrintStream", "flush", "()V", native_printstream},
    {"java/io/PrintStream", "print", "()V", native_printstream},
    {"java/io/PrintStream", "print", "(Ljava/lang/String;)V", native_printstream},
    {"java/io/PrintStream", "print", "(I)V", native_printstream},
    {"java/io/PrintStream", "print", "(J)V", native_printstream},
    {"java/io/PrintStream", "print", "(F)V", native_printstream},
    {"java/io/PrintStream", "print", "(D)V", native_printstream},
    {"java/io/PrintStream", "print", "(Z)V", native_printstream},
    {"java/io/PrintStream", "print", "(C)V", native_printstream},
    {"java/io/PrintStream", "print", "(Ljava/lang/Object;)V", native_printstream},
    {"java/io/PrintStream", "println", "()V", native_printstream},
    {"java/io/PrintStream", "println", "(Ljava/lang/String;)V", native_printstream},
    {"java/io/PrintStream", "println", "(I)V", native_printstream},
    {"java/io/PrintStream", "println", "(J)V", native_printstream},
    {"java/io/PrintStream", "println", "(F)V", native_printstream},
    {"java/io/PrintStream", "println", "(D)V", native_printstream},
    {"java/io/PrintStream", "println", "(Z)V", native_printstream},
    {"java/io/PrintStream", "println", "(C)V", native_printstream},
    {"java/io/PrintStream", "println", "(Ljava/lang/Object;)V", native_printstream},
    {"sun/management/VMManagementImpl", "getVersion0", "()Ljava/lang/String;", native_vmm_get_version0, 1},
    {"java/io/FileInputStream", "open0", "(Ljava/lang/String;)V", native_fis_open0},
    {"java/io/FileInputStream", "read0", "()I", native_fis_read0},
    {"java/io/FileInputStream", "readBytes", "([BII)I", native_fis_readBytes},
    {"java/io/FileInputStream", "close", "()V", native_fis_close},
    {"java/io/FileInputStream", "available0", "()I", native_fis_available0},
};

/* java/lang/ref/Reference 的高频私有 native。
   通用 lenient 桩会把 refersTo0 固定返回 0；这里按真实 referent 字段比较，
   并让 clear0 显式清空，避免引用处理/缓存判断长期走错误语义。 */
static int reference_builtin_invoke(Vm *vm, Frame *f, LoadedClass *decl,
                                    int argc, int has_receiver,
                                    const char *name, const char *desc) {
    if (!has_receiver || argc != 1 || !decl || !decl->name ||
        strcmp(decl->name, "java/lang/ref/Reference") != 0)
        return -1;

    int is_refers = (strcmp(name, "refersTo0") == 0 &&
                     strcmp(desc, "(Ljava/lang/Object;)Z") == 0);
    int is_clear = (strcmp(name, "clear0") == 0 && strcmp(desc, "()V") == 0);
    if (!is_refers && !is_clear) return -1;
    if (f->sp < argc + 1) return -1;

    Value recv = f->stack[f->sp - 1 - argc];
    if (recv.kind != VAL_REF) return -1;
    Obj *ro = heap_get(vm, recv.data);
    if (!ro || ro->kind != OBJ_INSTANCE || !ro->slots) return -1;

    static Vm *s_vm;
    static int s_referent_slot = -2;
    if (s_vm != vm) {
        s_vm = vm;
        s_referent_slot = -2;
    }
    if (s_referent_slot == -2) {
        s_referent_slot = -1;
        LoadedClass *rc = cl_load(vm->loader, "java/lang/ref/Reference");
        LoadedClass *fd = NULL;
        int fi = -1;
        if (rc && field_find_chain(vm, rc, "referent", &fd, &fi) == 0 && fd) {
            int base = instance_base(vm, fd);
            int fslot = instance_slot_index(&fd->cf, fi);
            if (base >= 0 && fslot >= 0) s_referent_slot = base + fslot;
        }
    }
    if (s_referent_slot < 0 || s_referent_slot >= ro->slot_count) return -1;

    if (is_clear) {
        inst_slot_set_ref(ro, s_referent_slot, -1);
        f->sp -= argc + 1;
        return 0;
    }

    Value target = f->stack[f->sp - argc];
    int referent_h = inst_slot_ref(ro, s_referent_slot);
    int target_h = (target.kind == VAL_REF) ? target.data : -1;
    int same = (referent_h == target_h);

    f->sp -= argc + 1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(same);
    return 0;
}

/* 调用一个 native 方法：按 (owner, name, desc) 查表；表外的方法视为未实现。
   has_receiver=0 表示静态 native（S2 没有，但接口先留好）。 */
static int native_invoke_impl(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                              int argc, int has_receiver, uint32_t call_pc,
                              const char *name, const char *desc);

int native_invoke(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                         int argc, int has_receiver, uint32_t call_pc) {
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!name || !desc) return -1;
    double _pt0 = PROF_T0();
    int _rc = native_invoke_impl(vm, f, decl, m, argc, has_receiver, call_pc, name, desc);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("native_invoke");
        double _dt = prof_now_ms() - _pt0;
        prof_add(s_slot, _dt, 1);
        prof_sample_native(decl->name, name, _dt);
    }
    return _rc;
}

static int native_invoke_impl(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                              int argc, int has_receiver, uint32_t call_pc,
                              const char *name, const char *desc) {
    /* JDK 类静态初始化中的 JNI 注册/缓存钩子，在纯托管解释器中为空操作。 */
    if (!has_receiver && strcmp(desc, "()V") == 0 &&
        (strcmp(name, "registerNatives") == 0 || strcmp(name, "initIDs") == 0))
        return 0;

    int reference_builtin_rc =
        reference_builtin_invoke(vm, f, decl, argc, has_receiver, name, desc);
    if (reference_builtin_rc >= 0) return reference_builtin_rc;

#if defined(_WIN32) || defined(__CYGWIN__)
    /* ReferenceHandler 守护线程在无引用可处理时会循环调用
       waitForReferencePendingList()。VM 不做真实引用入队，默认桩立即返回会
       形成忙等并反复让出 VM 锁。这里在释放 VM 锁的情况下限时挂起，避免空转，
       同时保持对停止/关闭的响应（最多 50ms 唤醒一次）。 */
    if (strcmp(decl->name, "java/lang/ref/Reference") == 0 &&
        strcmp(name, "waitForReferencePendingList") == 0) {
        int _tk = vm_block_begin(vm);
        Sleep(50);
        if (vm->stopping) {
            /* VM 正在退出：引用处理线程不能回到 Java 循环再访问即将释放的堆。
               此时 vm 锁已释放，直接结束该 daemon OS 线程并标记死亡。 */
            CsgvThreadState *_rts = csgv_tls_get();
            if (_rts) _rts->alive = 0;
            ExitThread(0);
        }
        if (_tk) vm_block_end(vm, _tk);
        return 0;
    }
#endif
    /* 按 MethodInfo 地址缓存注册表查找结果（类加载后地址固定）：-1 表示表中没有。 */
    enum { NATIVE_CACHE_CAP = 8192 };
    static const MethodInfo *s_nc_m[NATIVE_CACHE_CAP];
    static int s_nc_idx[NATIVE_CACHE_CAP];
    size_t _nh = ((size_t)(uintptr_t)m >> 4) & (NATIVE_CACHE_CAP - 1);
    int _nidx = -2;
    for (int _p = 0; _p < 8; _p++) {
        size_t _s = (_nh + (size_t)_p) & (NATIVE_CACHE_CAP - 1);
        if (s_nc_m[_s] == m) { _nidx = s_nc_idx[_s]; break; }
        if (!s_nc_m[_s]) break;
    }
    if (_nidx == -2) {
        _nidx = -1;
        for (size_t i = 0; i < sizeof(NATIVES) / sizeof(NATIVES[0]); i++) {
            const NativeEntry *e = &NATIVES[i];
            if (strcmp(e->owner, decl->name) != 0) continue;
            if (strcmp(e->name, name) != 0 || strcmp(e->desc, desc) != 0) continue;
            _nidx = (int)i;
            break;
        }
        for (int _p = 0; _p < 8; _p++) {
            size_t _s = (_nh + (size_t)_p) & (NATIVE_CACHE_CAP - 1);
            if (!s_nc_m[_s]) {
                s_nc_idx[_s] = _nidx;
                __sync_synchronize();
                s_nc_m[_s] = m;
                break;
            }
        }
    }
    if (_nidx >= 0) {
        const NativeEntry *e = &NATIVES[_nidx];
        if (!has_receiver && !e->is_static) {
            fprintf(stderr, "csgv: native method %s.%s%s expects a receiver\n",
                    decl->name, name, desc);
            return -1;
        }
        return e->fn(vm, f, decl, m, argc, call_pc);
    }
    if (!getenv("CSG_STRICT_NATIVES")) {
        /* 真实 JDK 类库启动阶段的内部钩子：记录缺失但在非严格模式按返回类型给默认值，
           让主流程继续；关键语义由注册表/VM 特判提供。 */
        int total = argc + (has_receiver ? 1 : 0);
        if (f->sp < total) return -1;
        f->sp -= total;
        const char *ret = strchr(desc, ')');
        ret = ret ? ret + 1 : NULL;
        if (ret && ret[0] != 'V') {
            if (ret[0] == 'J') return push_long(f, 0);
            if (ret[0] == 'D') return push_double(f, 0.0);
            if (ret[0] == 'L' || ret[0] == '[') {
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_null();
                return 0;
            }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
        }
        return 0;
    }
    fprintf(stderr, "csgv: unsupported native method %s.%s%s\n", decl->name, name,
            desc);
    return -1;
}


/* ---------- JDK17 轻量 MethodHandles / VarHandle / Unsafe 适配 ---------- */

static const char *desc_skip_type(const char *p) {
    if (!p) return NULL;
    while (*p == '[') p++;
    if (*p == 'L') {
        /* 手写扫描到 ';'：描述符通常很短，避免每次经 Cygwin 进 strchr。 */
        p++;
        while (*p && *p != ';') p++;
        return *p == ';' ? p + 1 : NULL;
    }
    switch (*p) {
        case 'Z': case 'B': case 'C': case 'S': case 'I': case 'J': case 'F': case 'D':
            return p + 1;
        default:
            return NULL;
    }
}

/* 解析方法参数为单字符类型数组；引用类型统一记为 'L'。 */
int desc_arg_types(const char *desc, char *types, int max) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= max) return -1;
        char t = *p;
        const char *q = desc_skip_type(p);
        if (!q) return -1;
        types[n++] = (t == 'L' || t == '[') ? 'L' : t;
        p = q;
    }
    return n;
}

char desc_ret_type(const char *desc) {
    const char *p = desc;
    if (!p) return 'V';
    while (*p && *p != ')') p++;
    if (*p != ')' || !p[1]) return 'V';
    return (p[1] == 'L' || p[1] == '[') ? 'L' : p[1];
}

static int pop_typed_value(Frame *f, char t, Value *out) {
    memset(out, 0, sizeof(*out));
    if (t == 'J') {
        int64_t x = 0;
        if (pop_long(f, &x) != 0) return -1;
        out->kind = VAL_LONG;
        out->ldata = x;
        return 0;
    }
    if (t == 'D') {
        double x = 0;
        if (pop_double(f, &x) != 0) return -1;
        out->kind = VAL_DOUBLE;
        out->ddata = x;
        return 0;
    }
    if (f->sp < 1) return -1;
    *out = f->stack[--f->sp];
    return 0;
}

/* 依次弹出全部参数（按调用点描述符的实际类型，含 long/double 双槽）。 */
int pop_method_args(Frame *f, const char *desc, Value *args, int *out_n) {
    char types[32];
    int n = desc_arg_types(desc, types, 32);
    if (n < 0) return -1;
    for (int i = n - 1; i >= 0; i--) {
        if (pop_typed_value(f, types[i], &args[i]) != 0) return -1;
    }
    if (out_n) *out_n = n;
    return 0;
}

int push_typed_result(Frame *f, char t, Value v) {
    if (t == 'V') return 0;
    if (f->sp >= f->stack_cap) return -1;
    if (t == 'J') return push_long(f, v.ldata);
    if (t == 'D') return push_double(f, v.ddata);
    if (t == 'L') {
        if (v.kind == VAL_NULL) { f->stack[f->sp++] = v_null(); return 0; }
        f->stack[f->sp++] = v_ref((int32_t)v.data);
        return 0;
    }
    f->stack[f->sp++] = v_int((int32_t)v.data);
    return 0;
}

int alloc_fake_instance(Vm *vm, const char *class_name) {
    LoadedClass *lc = cl_load(vm->loader, class_name);
    if (!lc) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->is_fake = 1;
    o->inst_class = lc;
    o->native_fd = -1;
    o->native_aux = -1;
    o->native_handle = -1;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    return h;
}

int alloc_lookup_obj(Vm *vm, const char *lookup_class) {
    int h = heap_alloc(vm, OBJ_LOOKUP);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    if (lookup_class) {
        o->elem_cls = vm_dup_str(lookup_class);
    }
    return h;
}

int alloc_var_handle(Vm *vm, const char *owner, const char *field,
                            int is_static) {
    int h = heap_alloc(vm, OBJ_VAR_HANDLE);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->elem_cls = vm_dup_str(owner ? owner : "");
    o->text = vm_dup_str(field ? field : "");
    o->text_owned = 1;
    o->length = is_static;
    return h;
}


static int value_equals_for_value(const Value *cv, const char *fdesc,
                                  const Value *expected) {
    if (fdesc && (fdesc[0] == 'L' || fdesc[0] == '[')) {
        if (expected->kind == VAL_NULL || expected->kind == VAL_REF) {
            int eh = expected->kind == VAL_REF ? (int)expected->data : -1;
            int cur = cv->kind == VAL_REF ? (int)cv->data : -1;
            return eh == cur;
        }
        return 0;
    }
    if (fdesc && fdesc[0] == 'J')
        return cv->kind == VAL_LONG && cv->ldata == expected->ldata;
    if (fdesc && fdesc[0] == 'D')
        return cv->kind == VAL_DOUBLE && cv->ddata == expected->ddata;
    if (fdesc && fdesc[0] == 'F')
        return cv->kind == VAL_FLOAT && cv->fdata == expected->fdata;
    return cv->kind == VAL_INT && cv->data == expected->data;
}
static int value_equals_for_field(const ClValue *cv, const char *fdesc,
                                  const Value *expected) {
    if (fdesc && (fdesc[0] == 'L' || fdesc[0] == '[')) {
        if (expected->kind == VAL_NULL || expected->kind == VAL_REF) {
            int eh = expected->kind == VAL_REF ? (int)expected->data : -1;
            int cur = cv->kind == VAL_REF ? (int)cv->data : -1;
            return eh == cur;
        }
        return 0;
    }
    if (fdesc && fdesc[0] == 'J')
        return cv->kind == VAL_LONG && cv->ldata == expected->ldata;
    if (fdesc && fdesc[0] == 'D')
        return cv->kind == VAL_DOUBLE && cv->ddata == expected->ddata;
    if (fdesc && fdesc[0] == 'F')
        return cv->kind == VAL_FLOAT && cv->fdata == expected->fdata;
    return cv->kind == VAL_INT && cv->data == expected->data;
}

int obj_field_access(Vm *vm, const Value *objv, const char *field_name,
                            Obj **out_obj, int *out_si, const char **out_desc) {
    if (objv->kind != VAL_REF) return -1;
    Obj *o = heap_get(vm, objv->data);
    if (!o) return -1;
    if (!o->inst_class || !o->slots) {
        if (!obj_meta_class(vm, o)) return -1;
    }
    if (!o->inst_class || !o->slots) return -1;
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, o->inst_class, field_name, &decl, &fi) != 0)
        return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return -1;
    *out_obj = o;
    *out_si = si;
    if (out_desc)
        *out_desc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
    return 0;
}

/* 判断 java.nio.ByteOrder 实例是否为 BIG_ENDIAN（默认/未知按 LITTLE_ENDIAN 处理）。 */
int byte_order_is_big(Vm *vm, Value ordv) {
    if (ordv.kind == VAL_REF) {
        Obj *bo = heap_get(vm, ordv.data);
        if (bo) {
            Value nv = obj_field_value_any(vm, bo, "name");
            const char *ns = (nv.kind == VAL_REF) ? value_as_string(vm, &nv) : NULL;
            if (!ns && bo->text) ns = bo->text;
            if (ns) return strcmp(ns, "BIG_ENDIAN") == 0;
        }
    }
    return 0;
}

int field_updater_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc) {
    Obj *vh = (f->sp >= argc + 1 && f->stack[f->sp - 1 - argc].kind == VAL_REF)
                  ? heap_get(vm, f->stack[f->sp - 1 - argc].data) : NULL;
    if (!vh || !vh->text) return -1;
    Value args[8];
    int n = 0;
    if (pop_method_args(f, desc, args, &n) != 0) return -1;
    if (f->sp < 1) return -1;
    f->sp--; /* receiver */
    char ret = desc_ret_type(desc);
    if (n < 1) {
        Value z; memset(&z, 0, sizeof(z));
        return push_typed_result(f, ret, z);
    }
    if (args[0].kind != VAL_REF) {
        Value z; memset(&z, 0, sizeof(z));
        if (ret == 'Z') return push_typed_result(f, ret, v_int(0));
        return push_typed_result(f, ret, z);
    }
    Obj *target = NULL;
    int si = -1;
    const char *fdesc = NULL;
    if (obj_field_access(vm, &args[0], vh->text, &target, &si, &fdesc) != 0) return -1;
    if (strstr(name, "compareAndSet") || strstr(name, "weakCompareAndSet")) {
        Value cur = inst_slot_load(target, si);
        int ok = (n >= 3) ? value_equals_for_value(&cur, fdesc, &args[1]) : 0;
        if (ok) inst_slot_store(target, si, &args[2]);
        return push_typed_result(f, ret, v_int(ok));
    }
    if (strstr(name, "getAndSet")) {
        Value old = inst_slot_load(target, si);
        if (n >= 2) inst_slot_store(target, si, &args[1]);
        return push_typed_result(f, ret, old);
    }
    /* Atomic{Integer,Long}FieldUpdater 的数值便捷方法：getAndAdd/addAndGet/incrementAndGet/
     * decrementAndGet/getAndIncrement/getAndDecrement（原先未处理而落入默认值，计数永不变化，
     * 导致 reactor SinkManySerialized 的 WIP 泄漏、Lettuce 事件发布死循环）。 */
    {
        int is_inc = strcmp(name, "incrementAndGet") == 0 || strcmp(name, "getAndIncrement") == 0;
        int is_dec = strcmp(name, "decrementAndGet") == 0 || strcmp(name, "getAndDecrement") == 0;
        int is_add = (strcmp(name, "addAndGet") == 0 || strcmp(name, "getAndAdd") == 0) && n >= 2;
        if (is_inc || is_dec || is_add) {
            int ret_new = strcmp(name, "incrementAndGet") == 0 || strcmp(name, "decrementAndGet") == 0 ||
                          strcmp(name, "addAndGet") == 0;
            if (fdesc && fdesc[0] == 'J') {
                int64_t cur = inst_slot_kind(target, si) == VAL_LONG ? inst_slot_load(target, si).ldata : 0;
                int64_t delta = is_add ? args[1].ldata : (is_inc ? 1 : -1);
                inst_slot_set_long(target, si, cur + delta);
                return push_typed_result(f, ret, v_long(ret_new ? cur + delta : cur));
            } else {
                int32_t cur = inst_slot_int(target, si);
                int32_t delta = is_add ? args[1].data : (is_inc ? 1 : -1);
                inst_slot_set_int(target, si, cur + delta);
                return push_typed_result(f, ret, v_int(ret_new ? cur + delta : cur));
            }
        }
    }
    if (strncmp(name, "get", 3) == 0 && !strstr(name, "And")) {
        return push_typed_result(f, ret, inst_slot_load(target, si));
    }
    if (strncmp(name, "set", 3) == 0 || strncmp(name, "lazySet", 7) == 0) {
        if (n >= 2) inst_slot_store(target, si, &args[1]);
        if (ret == 'V') return 0;
        return push_typed_result(f, ret, v_null());
    }
    Value z; memset(&z, 0, sizeof(z));
    return push_typed_result(f, ret, z);
}

int var_handle_invoke(Vm *vm, Frame *f, const char *name,
                             const char *desc, int argc) {
    Value vh_recv = f->stack[f->sp - 1 - argc];
    if (strcmp(name, "withInvokeExactBehavior") == 0 || strcmp(name, "withInvokeBehavior") == 0) {
        f->sp -= argc + 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = vh_recv;
        return 0;
    }
    Obj *vh = heap_get(vm, f->stack[f->sp - 1 - argc].data);
    if (!vh || !vh->elem_cls || !vh->text) return -1;
    Value args[8];
    int n = 0;
    if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return -1;
    if (f->sp < 1) return -1;
    f->sp--; /* receiver VarHandle */
    if (strcmp(vh->text, "$barray") == 0) {
        /* MethodHandles.byteArrayViewVarHandle：字节数组的指定端序视图（MD5/SHA 等使用）。 */
        char ret = desc_ret_type(desc);
        Value z; memset(&z, 0, sizeof(z));
        Value defv = (ret == 'L') ? v_null() : z;
        if (n < 2 || args[0].kind != VAL_REF) return push_typed_result(f, ret, defv);
        Obj *arr = heap_get(vm, args[0].data);
        int32_t off = 0; value_as_int(&args[1], &off);
        char e = vh->elem_cls[0] == '[' ? vh->elem_cls[1] : vh->elem_cls[0];
        if (!e) e = 'I';
        int w = (e == 'J' || e == 'D') ? 8 : (e == 'I' || e == 'F') ? 4 : (e == 'S' || e == 'C') ? 2 : 1;
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || off < 0 || off + w > arr->length)
            return push_typed_result(f, ret, defv);
        int big = vh->native_aux ? 1 : 0;
        uint64_t cur = 0;
        for (int i = 0; i < w; i++) {
            unsigned char b = (unsigned char)(arr->ints[off + i] & 0xFF);
            if (big) cur = (cur << 8) | b;
            else cur |= ((uint64_t)b) << (8 * i);
        }
        #define VBAR_SET64(val64) do { uint64_t _v = (uint64_t)(val64); \
            for (int _i = 0; _i < w; _i++) { unsigned char _b = (unsigned char)((_v >> (big ? (8 * (w - 1 - _i)) : (8 * _i))) & 0xFF); \
                arr->ints[off + _i] = (int32_t)(int8_t)_b; } } while (0)
        int is_cas = strstr(name, "compareAndSet") != NULL || strstr(name, "weakCompareAndSet") != NULL ||
                     strstr(name, "compareAndExchange") != NULL;
        int is_exchange = strstr(name, "compareAndExchange") != NULL;
        if (is_cas && n >= 4) {
            uint64_t expected = 0, nv = 0;
            if (e == 'J' || e == 'D') { expected = (uint64_t)args[2].ldata; nv = (uint64_t)args[3].ldata; }
            else { int32_t ep = 0, np = 0; value_as_int(&args[2], &ep); value_as_int(&args[3], &np); expected = (uint32_t)ep; nv = (uint32_t)np; }
            uint64_t mask = (w == 8) ? ~0ULL : ((1ULL << (8 * w)) - 1);
            int ok = ((cur & mask) == (expected & mask));
            if (ok) VBAR_SET64(nv);
            if (is_exchange) return push_typed_result(f, ret, (e == 'J') ? v_long((int64_t)cur) : v_int((int32_t)cur));
            return push_typed_result(f, ret, v_int(ok));
        }
        if ((strstr(name, "getAndSet") || strstr(name, "getAndAdd")) && n >= 3) {
            int is_add = strstr(name, "getAndAdd") != NULL;
            uint64_t nv = cur;
            if (e == 'J' || e == 'D') nv = is_add ? cur + (uint64_t)args[2].ldata : (uint64_t)args[2].ldata;
            else { int32_t pv = 0; value_as_int(&args[2], &pv); nv = is_add ? cur + (uint32_t)pv : (uint32_t)pv; }
            VBAR_SET64(nv);
            if (e == 'J') return push_typed_result(f, ret, v_long((int64_t)cur));
            return push_typed_result(f, ret, v_int((int32_t)cur));
        }
        if (strncmp(name, "set", 3) == 0 && n >= 3) {
            uint64_t nv = 0;
            if (e == 'J' || e == 'D') nv = (uint64_t)args[2].ldata;
            else { int32_t pv = 0; value_as_int(&args[2], &pv); nv = (uint32_t)pv; }
            VBAR_SET64(nv);
            return 0;
        }
        /* get / getVolatile / getAcquire / getOpaque 等 */
        if (e == 'J') return push_typed_result(f, ret, v_long((int64_t)cur));
        if (e == 'S') return push_typed_result(f, ret, v_int((int32_t)(int16_t)cur));
        if (e == 'C') return push_typed_result(f, ret, v_int((int32_t)(uint16_t)cur));
        if (e == 'B') return push_typed_result(f, ret, v_int((int32_t)(int8_t)cur));
        return push_typed_result(f, ret, v_int((int32_t)cur));
        #undef VBAR_SET64
    }
    if (vh->text && strcmp(vh->text, "$array") == 0) {
        /* J4-C 最小数组 VarHandle：AtomicLongArray 等使用 MethodHandles.arrayElementVarHandle。 */
        if (n < 2 || args[0].kind != VAL_REF) {
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, desc_ret_type(desc), z);
        }
        Obj *arr = heap_get(vm, args[0].data);
        int32_t ix = 0; value_as_int(&args[1], &ix);
        if (!arr || ix < 0 || ix >= arr->length) {
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, desc_ret_type(desc), z);
        }
        char ret = desc_ret_type(desc);
        int is_cas = strstr(name, "compareAndSet") != NULL ||
                     strstr(name, "weakCompareAndSet") != NULL ||
                     strstr(name, "compareAndExchange") != NULL;
        int is_exchange = strstr(name, "compareAndExchange") != NULL;
        if (arr->kind == OBJ_LONG_ARRAY && arr->longs) {
            int64_t cur = arr->longs[ix];
            if (is_cas && n >= 4) {
                int64_t expected = args[2].ldata, nv = args[3].ldata;
                int ok = (cur == expected);
                if (ok) arr->longs[ix] = nv;
                return push_typed_result(f, ret, is_exchange ? v_long(cur) : v_int(ok));
            }
            if (strstr(name, "getAndAdd") && n >= 3) {
                int64_t delta = args[2].ldata;
                arr->longs[ix] = cur + delta;
                return push_typed_result(f, ret, v_long(cur));
            }
            if (strstr(name, "getAndSet") && n >= 3) {
                arr->longs[ix] = args[2].ldata;
                return push_typed_result(f, ret, v_long(cur));
            }
            if (strncmp(name, "set", 3) == 0 && n >= 3) {
                arr->longs[ix] = args[2].ldata;
                return 0;
            }
            if (strncmp(name, "get", 3) == 0) return push_typed_result(f, ret, v_long(cur));
        } else if (obj_is_prim_array(arr->kind) && arr->ints) {
            int32_t cur = arr->ints[ix];
            if (is_cas && n >= 4) {
                int32_t expected = 0, nv = 0; value_as_int(&args[2], &expected); value_as_int(&args[3], &nv);
                int ok = (cur == expected);
                if (ok) arr->ints[ix] = nv;
                return push_typed_result(f, ret, is_exchange ? v_int(cur) : v_int(ok));
            }
            if (strstr(name, "getAndAdd") && n >= 3) {
                int32_t delta = 0; value_as_int(&args[2], &delta);
                arr->ints[ix] = cur + delta;
                return push_typed_result(f, ret, v_int(cur));
            }
            if (strstr(name, "getAndSet") && n >= 3) {
                int32_t nv = 0; value_as_int(&args[2], &nv); arr->ints[ix] = nv;
                return push_typed_result(f, ret, v_int(cur));
            }
            if (strncmp(name, "set", 3) == 0 && n >= 3) {
                int32_t nv = 0; value_as_int(&args[2], &nv); arr->ints[ix] = nv;
                return 0;
            }
            if (strncmp(name, "get", 3) == 0) return push_typed_result(f, ret, v_int(cur));
        } else if (obj_is_ref_array(arr->kind) && arr->refs) {
            int32_t cur = arr->refs[ix];
            Value curv = cur >= 0 ? v_ref(cur) : v_null();
            if (is_cas && n >= 4) {
                int ok = (args[2].kind == VAL_REF) && (args[2].data == cur);
                if (ok) arr->refs[ix] = (args[3].kind == VAL_REF) ? args[3].data : -1;
                return push_typed_result(f, ret, is_exchange ? curv : v_int(ok));
            }
            if (strstr(name, "getAndSet") && n >= 3) {
                arr->refs[ix] = (args[2].kind == VAL_REF) ? args[2].data : -1;
                return push_typed_result(f, ret, curv);
            }
            if (strncmp(name, "set", 3) == 0 && n >= 3) {
                arr->refs[ix] = (args[2].kind == VAL_REF) ? args[2].data : -1;
                return 0;
            }
            if (strncmp(name, "get", 3) == 0) return push_typed_result(f, ret, curv);
        }
        Value z; memset(&z, 0, sizeof(z));
        return push_typed_result(f, ret, z);
    }
    if (vh->length) {
        /* 静态字段版本暂未启用：返回默认值，避免破坏静态初始化。 */
        Value z; memset(&z, 0, sizeof(z));
        return push_typed_result(f, desc_ret_type(desc), z);
    }
    Obj *target = NULL;
    int si = -1;
    const char *fdesc = NULL;
    if (obj_field_access(vm, &args[0], vh->text, &target, &si, &fdesc) != 0) {
        fprintf(stderr, "csgv: VarHandle target %s.%s not found\n",
                vh->elem_cls, vh->text);
        return -1;
    }
    char ret = desc_ret_type(desc);
    int is_cas = strstr(name, "compareAndSet") != NULL ||
                 strstr(name, "weakCompareAndSet") != NULL ||
                 strstr(name, "compareAndExchange") != NULL;
    int is_exchange = strstr(name, "compareAndExchange") != NULL;
    int is_get = strncmp(name, "get", 3) == 0 &&
                 !strstr(name, "And") && !strstr(name, "Set");
    if (strstr(name, "getAndSet")) is_get = 0;
    if (strstr(name, "getAndAdd")) is_get = 0;
    if (strstr(name, "getAndBitwise")) is_get = 0;

    if (is_cas && n >= 3) {
        Value cur = inst_slot_load(target, si);
        int ok = value_equals_for_value(&cur, fdesc, &args[1]);
        if (ok) inst_slot_store(target, si, &args[2]);
        if (is_exchange) return push_typed_result(f, ret, cur);
        return push_typed_result(f, ret, ok ? v_int(1) : v_int(0));
    }
    if (strstr(name, "getAndSet") && n >= 2) {
        Value old = inst_slot_load(target, si);
        inst_slot_store(target, si, &args[1]);
        return push_typed_result(f, ret, old);
    }
    if (strstr(name, "getAndAdd") && n >= 2) {
        Value old = inst_slot_load(target, si);
        if (fdesc && fdesc[0] == 'J') {
            int64_t cur = inst_slot_kind(target, si) == VAL_LONG ? old.ldata : 0;
            inst_slot_set_long(target, si, cur + args[1].ldata);
        } else {
            int32_t cur = inst_slot_int(target, si);
            inst_slot_set_int(target, si, cur + args[1].data);
        }
        return push_typed_result(f, ret, old);
    }
    if (strstr(name, "getAndBitwise")) {
        Value old = inst_slot_load(target, si);
        int is_or = strstr(name, "Or") != NULL, is_and = strstr(name, "And") != NULL;
        if (fdesc && fdesc[0] == 'J') {
            int64_t cur = old.ldata;
            if (is_or) cur |= args[1].ldata;
            else if (is_and) cur &= args[1].ldata;
            else cur ^= args[1].ldata;
            inst_slot_set_long(target, si, cur);
        } else {
            int32_t cur = old.data;
            if (is_or) cur |= args[1].data;
            else if (is_and) cur &= args[1].data;
            else cur ^= args[1].data;
            inst_slot_set_int(target, si, cur);
        }
        return push_typed_result(f, ret, old);
    }
    if (is_get) {
        return push_typed_result(f, ret, inst_slot_load(target, si));
    }
    if (strncmp(name, "set", 3) == 0 && n >= 2) {
        inst_slot_store(target, si, &args[1]);
        return 0;
    }
    /* 未识别 VarHandle 操作：按返回类型默认值。 */
    if (getenv("CSG_DEBUG_VH"))
        fprintf(stderr, "csgv: unhandled VarHandle.%s%s\n", name, desc);
    Value z; memset(&z, 0, sizeof(z));
    return push_typed_result(f, ret, z);
}

/* Unsafe 字段偏移令牌表：offset 1..N 映射到 (类名, 字段名) */
typedef struct { char *cls; char *field; } UnsafeFieldToken;
static UnsafeFieldToken *g_uf_tokens = NULL;
static int g_uf_count = 0, g_uf_cap = 0;

static int64_t unsafe_token_for(Vm *vm, const char *cls, const char *field) {
    for (int i = 0; i < g_uf_count; i++) {
        if (strcmp(g_uf_tokens[i].cls, cls ? cls : "") == 0 &&
            strcmp(g_uf_tokens[i].field, field ? field : "") == 0)
            return (int64_t)(i + 1);
    }
    if (g_uf_count >= g_uf_cap) {
        int nc = g_uf_cap ? g_uf_cap * 2 : 32;
        UnsafeFieldToken *nt = realloc(g_uf_tokens, (size_t)nc * sizeof(*nt));
        if (!nt) return 0;
        g_uf_tokens = nt; g_uf_cap = nc;
    }
    UnsafeFieldToken *t = &g_uf_tokens[g_uf_count];
    t->cls = vm_dup_str(cls ? cls : "");
    t->field = vm_dup_str(field ? field : "");
    if (!t->cls || !t->field) return 0;
    g_uf_count++;
    (void)vm;
    return (int64_t)g_uf_count;
}

static const char *unsafe_token_field(int64_t token) {
    if (token <= 0 || token > g_uf_count) return NULL;
    return g_uf_tokens[token - 1].field;
}

int reflect_new_array(Vm *vm, const char *cls_name, int32_t len);

int unsafe_classify_fast(const char *name, const char *desc) {
    if (!name || !desc) return 99;
    if ((strcmp(name, "getReferenceAcquire") == 0 ||
         strcmp(name, "getReferenceVolatile") == 0 ||
         strcmp(name, "getReference") == 0 ||
         strcmp(name, "getObjectVolatile") == 0 ||
         strcmp(name, "getObject") == 0) &&
        strcmp(desc, "(Ljava/lang/Object;J)Ljava/lang/Object;") == 0) return 1;
    if ((strcmp(name, "compareAndSetReference") == 0 ||
         strcmp(name, "compareAndSetObject") == 0) &&
        strcmp(desc, "(Ljava/lang/Object;JLjava/lang/Object;Ljava/lang/Object;)Z") == 0) return 2;
    if ((strcmp(name, "putReferenceRelease") == 0 ||
         strcmp(name, "putReferenceVolatile") == 0 ||
         strcmp(name, "putReference") == 0 ||
         strcmp(name, "putReferenceOpaque") == 0 ||
         strcmp(name, "putObjectVolatile") == 0 ||
         strcmp(name, "putObject") == 0) &&
        strcmp(desc, "(Ljava/lang/Object;JLjava/lang/Object;)V") == 0) return 3;
    return 99;
}

int unsafe_invoke_fast(Vm *vm, Frame *f, CpMethodRes *mr, uint32_t at) {
    vm->cur_at = at;
    uint8_t op = mr->pad0;
    if (op == 1 && f->sp >= 4) {
        Value *base = &f->stack[f->sp - 4];
        if (base[1].kind == VAL_REF && base[2].kind == VAL_LONG) {
            Obj *tarr = heap_get(vm, base[1].data);
            if (tarr && obj_is_ref_array(tarr->kind)) {
                int64_t idx = base[2].ldata;
                int32_t h0 = (tarr->refs && idx >= 0 && idx < tarr->length) ? tarr->refs[idx] : -1;
                base[0] = (h0 >= 0) ? v_ref(h0) : v_null();
                f->sp -= 3;
                return 0;
            }
        }
    } else if (op == 2 && f->sp >= 6) {
        Value *base = &f->stack[f->sp - 6];
        if (base[1].kind == VAL_REF && base[2].kind == VAL_LONG) {
            Obj *tarr = heap_get(vm, base[1].data);
            if (tarr && obj_is_ref_array(tarr->kind) && tarr->refs) {
                int64_t idx = base[2].ldata;
                if (idx >= 0 && idx < tarr->length) {
                    int32_t eh = (base[4].kind == VAL_REF) ? base[4].data : -1;
                    int ok = (tarr->refs[idx] == eh);
                    if (ok) tarr->refs[idx] = (base[5].kind == VAL_REF) ? base[5].data : -1;
                    base[0] = v_int(ok ? 1 : 0);
                    f->sp -= 5;
                    return 0;
                }
            }
        }
    } else if (op == 3 && f->sp >= 5) {
        Value *base = &f->stack[f->sp - 5];
        if (base[1].kind == VAL_REF && base[2].kind == VAL_LONG) {
            Obj *tarr = heap_get(vm, base[1].data);
            if (tarr && obj_is_ref_array(tarr->kind) && tarr->refs) {
                int64_t idx = base[2].ldata;
                if (idx >= 0 && idx < tarr->length) {
                    tarr->refs[idx] = (base[4].kind == VAL_REF) ? base[4].data : -1;
                    f->sp -= 5;
                    return 0;
                }
            }
        }
    }
    return unsafe_invoke(vm, f, mr->name, mr->desc, mr->argc);
}

int base64_encode_block_fast(Vm *vm, Frame *f) {
    if (f->sp < 7) return 0;
    Value *base = &f->stack[f->sp - 7];
    if (base[0].kind == VAL_NULL || base[1].kind != VAL_REF || base[4].kind != VAL_REF) return 0;
    int32_t sp0 = 0, sl = 0, dp0 = 0, is_url = 0;
    if (value_as_int(&base[2], &sp0) != 0 || value_as_int(&base[3], &sl) != 0 ||
        value_as_int(&base[5], &dp0) != 0 || value_as_int(&base[6], &is_url) != 0) return 0;
    Obj *src = heap_get(vm, base[1].data);
    Obj *dst = heap_get(vm, base[4].data);
    if (!src || !dst || src->kind != OBJ_BYTE_ARRAY || dst->kind != OBJ_BYTE_ARRAY ||
        !src->ints || !dst->ints) return 0;
    if (sp0 < 0 || sl < sp0 || ((sl - sp0) % 3) != 0 || sl > src->length) return 0;
    int32_t out_n = ((sl - sp0) / 3) * 4;
    if (dp0 < 0 || (int64_t)dp0 + out_n > dst->length) return 0;
    static const char b64_std[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char b64_url[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const char *tab = is_url ? b64_url : b64_std;
    const int32_t *sp_ptr = src->ints;
    int32_t *dp_ptr = dst->ints;
    while (sp0 < sl) {
        uint32_t bits = ((uint32_t)(sp_ptr[sp0] & 0xFF) << 16) |
                        ((uint32_t)(sp_ptr[sp0 + 1] & 0xFF) << 8) |
                        ((uint32_t)(sp_ptr[sp0 + 2] & 0xFF));
        sp0 += 3;
        dp_ptr[dp0++] = (int8_t)tab[(bits >> 18) & 0x3F];
        dp_ptr[dp0++] = (int8_t)tab[(bits >> 12) & 0x3F];
        dp_ptr[dp0++] = (int8_t)tab[(bits >> 6) & 0x3F];
        dp_ptr[dp0++] = (int8_t)tab[bits & 0x3F];
    }
    f->sp -= 7;
    return 1;
}

int unsafe_invoke(Vm *vm, Frame *f, const char *name,
                         const char *desc, int argc) {
    Value args[8];
    int n = 0;
    if (pop_method_args(f, desc, args, &n) != 0) return -1;
    if (f->sp < 1) return -1;
    f->sp--; /* Unsafe receiver */
    char ret = desc_ret_type(desc);

    if (strcmp(name, "objectFieldOffset1") == 0 ||
        strcmp(name, "objectFieldOffset") == 0) {
        /* Netty 探测 Buffer.address 失败时应走非 Unsafe 兜底，而非拿到 0 偏移/地址。 */
        if (n == 1 && args[0].kind == VAL_REF) {
            Obj *fo0 = heap_get(vm, args[0].data);
            if (fo0 && fo0->kind == OBJ_FIELD && fo0->elem_cls &&
                strcmp(fo0->elem_cls, "java/nio/Buffer") == 0 &&
                fo0->text && strcmp(fo0->text, "address") == 0) {
                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchFieldException"), vm->cur_at) != 0) return -1;
                return 0;
            }
        }
        const char *cls = NULL;
        const char *field = NULL;
        if (n >= 2) {
            Obj *co = heap_get(vm, args[0].data);
            cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
            field = value_as_string(vm, &args[1]);
        } else if (n == 1 && args[0].kind == VAL_REF) {
            Obj *field_obj = heap_get(vm, args[0].data);
            if (field_obj) {
                if (field_obj->kind == OBJ_FIELD) {
                    cls = field_obj->elem_cls;
                    field = field_obj->text;
                } else {
                Value class_value = obj_field_value_any(vm, field_obj, "clazz");
                if (class_value.kind == VAL_REF) {
                    Obj *class_obj = heap_get(vm, class_value.data);
                    cls = (class_obj && class_obj->kind == OBJ_CLASS) ? class_obj->text : NULL;
                }
                Value name_value = obj_field_value_any(vm, field_obj, "name");
                if (name_value.kind == VAL_REF) field = value_as_string(vm, &name_value);
                }
            }
        }
        int64_t tok = unsafe_token_for(vm, cls, field);
        return push_typed_result(f, ret, v_long(tok));
    }
    if (strstr(name, "arrayBaseOffset") || strstr(name, "arrayIndexScale")) {
        int val = strstr(name, "IndexScale") ? 1 : 0;
        return push_typed_result(f, ret, v_int(val));
    }
    if (strcmp(name, "isBigEndian") == 0) {
        return push_typed_result(f, ret, v_int(0));
    }
    if (strcmp(name, "ensureClassInitialized") == 0 ||
        strcmp(name, "shouldBeInitialized") == 0) {
        if (strcmp(name, "ensureClassInitialized") == 0 && n >= 1) {
            Obj *co = heap_get(vm, args[0].data);
            if (co && co->kind == OBJ_CLASS && co->text && vm->loader) {
                LoadedClass *lc = cl_load(vm->loader, co->text);
                if (lc) ensure_initialized(vm, lc);
            }
        }
        return push_typed_result(f, ret, v_int(0));
    }
    if (strstr(name, "Fence")) return 0;
    if (strcmp(name, "allocateUninitializedArray") == 0 && n >= 2) {
        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
        int ah = reflect_new_array(vm, cls, (int32_t)args[1].data);
        if (ah < 0) return -1;
        return push_typed_result(f, 'L', v_ref(ah));
    }
    if (strcmp(name, "allocateInstance") == 0 && n >= 1) {
        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
        int oh = cls ? alloc_fake_instance(vm, cls) : -1;
        if (oh < 0) return -1;
        return push_typed_result(f, 'L', v_ref(oh));
    }

    /* ---- 原生（堆外）内存：DirectByteBuffer 等通过 Unsafe 直接操作真实 C 内存 ---- */
    if (strncmp(name, "allocateMemory", 14) == 0 && n >= 1) {
        int64_t sz = args[n - 1].ldata;
        void *p = calloc(1, sz > 0 ? (size_t)sz : 1);
        return push_typed_result(f, ret, v_long((int64_t)(intptr_t)p));
    }
    if (strncmp(name, "reallocateMemory", 16) == 0 && n >= 2) {
        void *p = realloc((void *)(intptr_t)args[n - 2].ldata,
                          args[n - 1].ldata > 0 ? (size_t)args[n - 1].ldata : 1);
        return push_typed_result(f, ret, v_long((int64_t)(intptr_t)p));
    }
    if (strncmp(name, "freeMemory", 10) == 0 && n >= 1) {
        if (args[n - 1].ldata) free((void *)(intptr_t)args[n - 1].ldata);
        return 0;
    }
    if (strncmp(name, "setMemory", 9) == 0 && n >= 3) {
        /* setMemory([Object o,] long addr|off, long bytes, byte value) */
        int has_o = (n >= 4);
        int64_t off = args[has_o ? 1 : 0].ldata, bytes = args[has_o ? 2 : 1].ldata;
        int val = args[has_o ? 3 : 2].data & 0xff;
        Obj *ao = (has_o && args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
        if (ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
            for (int64_t i = 0; i < bytes; i++)
                if (off + i >= 0 && off + i < ao->length) ao->ints[off + i] = (int8_t)val;
        } else if (!ao && off) {
            memset((void *)(intptr_t)off, val, (size_t)bytes);
        }
        return 0;
    }
    if (strncmp(name, "copyMemory", 10) == 0 && n >= 3 && strstr(name, "Swap") == NULL) {
        /* copyMemory(Object src, long srcOff, Object dst, long dstOff, long bytes) 或 (long, long, long) */
        Obj *so = NULL, *dobj = NULL; int64_t soff, doff, bytes;
        if (n >= 5) {
            so = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
            soff = args[1].ldata;
            dobj = (args[2].kind == VAL_REF) ? heap_get(vm, args[2].data) : NULL;
            doff = args[3].ldata; bytes = args[4].ldata;
        } else {
            soff = args[0].ldata; doff = args[1].ldata; bytes = args[2].ldata;
        }
        for (int64_t i = 0; i < bytes; i++) {
            int8_t b;
            if (so && so->kind == OBJ_BYTE_ARRAY && so->ints) {
                int64_t ix = soff + i;
                b = (ix >= 0 && ix < so->length) ? (int8_t)so->ints[ix] : 0;
            } else if (!so && soff) b = *((int8_t *)(intptr_t)soff + i);
            else break;
            if (dobj && dobj->kind == OBJ_BYTE_ARRAY && dobj->ints) {
                int64_t ix = doff + i;
                if (ix >= 0 && ix < dobj->length) dobj->ints[ix] = b;
            } else if (!dobj && doff) *((int8_t *)(intptr_t)doff + i) = b;
            else break;
        }
        return 0;
    }
    {
        /* 原生地址读写：getXxx/putXxx([null,] long addr [, value [, bigEndian]]) */
        int is_g = strncmp(name, "get", 3) == 0 && !strstr(name, "And") && !strstr(name, "Reference");
        int is_p = strncmp(name, "put", 3) == 0 && !strstr(name, "Reference");
        if ((is_g || is_p) && n >= 1) {
            int has_o = 0;
            if (n >= 2 && (args[0].kind == VAL_NULL || (args[0].kind == VAL_REF && args[0].data < 0))) has_o = 1;
            else if (n == 1 || (is_p && n == 2 && args[0].kind == VAL_LONG)) has_o = 0;
            else has_o = -1; /* 非空对象：走后面的字段/数组逻辑 */
            int ty = 0; int sz = 0;
            const char *tn = name + 3;
            if (strncmp(tn, "Byte", 4) == 0) { ty = 'B'; sz = 1; }
            else if (strncmp(tn, "Boolean", 7) == 0) { ty = 'Z'; sz = 1; }
            else if (strncmp(tn, "Short", 5) == 0) { ty = 'S'; sz = 2; }
            else if (strncmp(tn, "Char", 4) == 0) { ty = 'C'; sz = 2; }
            else if (strncmp(tn, "Int", 3) == 0) { ty = 'I'; sz = 4; }
            else if (strncmp(tn, "Long", 4) == 0) { ty = 'J'; sz = 8; }
            else if (strncmp(tn, "Float", 5) == 0) { ty = 'F'; sz = 4; }
            else if (strncmp(tn, "Double", 6) == 0) { ty = 'D'; sz = 8; }
            if (has_o >= 0 && sz) {
                int ai = has_o ? 1 : 0;
                int64_t addr = args[ai].ldata;
                int be = 0;
                if (addr) {
                    unsigned char *pp = (unsigned char *)(intptr_t)addr;
                    unsigned char tmp[8];
                    if (is_g) {
                        if (n > ai + 1) be = args[ai + 1].data;
                        memcpy(tmp, pp, (size_t)sz);
                        if (be) for (int i = 0; i < sz / 2; i++) { unsigned char t = tmp[i]; tmp[i] = tmp[sz - 1 - i]; tmp[sz - 1 - i] = t; }
                        switch (ty) {
                        case 'B': return push_typed_result(f, ret, v_int((int8_t)tmp[0]));
                        case 'Z': return push_typed_result(f, ret, v_int(tmp[0] != 0));
                        case 'S': { int16_t x; memcpy(&x, tmp, 2); return push_typed_result(f, ret, v_int(x)); }
                        case 'C': { uint16_t x; memcpy(&x, tmp, 2); return push_typed_result(f, ret, v_int(x)); }
                        case 'I': { int32_t x; memcpy(&x, tmp, 4); return push_typed_result(f, ret, v_int(x)); }
                        case 'J': { int64_t x; memcpy(&x, tmp, 8); return push_typed_result(f, ret, v_long(x)); }
                        case 'F': { float x; memcpy(&x, tmp, 4); return push_typed_result(f, ret, v_float(x)); }
                        default:  { double x; memcpy(&x, tmp, 8); return push_typed_result(f, ret, v_double(x)); }
                        }
                    } else if (n > ai + 1) {
                        const Value *vv = &args[ai + 1];
                        if (n > ai + 2) be = args[ai + 2].data;
                        switch (ty) {
                        case 'B': case 'Z': tmp[0] = (unsigned char)vv->data; break;
                        case 'S': case 'C': { uint16_t x = (uint16_t)vv->data; memcpy(tmp, &x, 2); break; }
                        case 'I': { int32_t x = vv->data; memcpy(tmp, &x, 4); break; }
                        case 'J': { int64_t x = vv->ldata; memcpy(tmp, &x, 8); break; }
                        case 'F': { float x = vv->kind == VAL_FLOAT ? vv->fdata : (float)vv->ddata; memcpy(tmp, &x, 4); break; }
                        default:  { double x = vv->ddata; memcpy(tmp, &x, 8); break; }
                        }
                        if (be) for (int i = 0; i < sz / 2; i++) { unsigned char t = tmp[i]; tmp[i] = tmp[sz - 1 - i]; tmp[sz - 1 - i] = t; }
                        memcpy(pp, tmp, (size_t)sz);
                        return 0;
                    }
                }
            }
        }
    }

    int is_cas = strstr(name, "compareAndSet") != NULL;
    int is_and_add = strstr(name, "getAndAdd") != NULL;
    int is_and_set = strstr(name, "getAndSet") != NULL;
    int is_and_bitwise = strstr(name, "getAndBitwise") != NULL;
    int is_get = strncmp(name, "get", 3) == 0 && !is_and_add && !is_and_set && !is_and_bitwise;
    int is_put = strncmp(name, "put", 3) == 0;

    if ((is_cas || is_and_add || is_and_set || is_and_bitwise || is_get || is_put) && n >= 2) {
        const Value *objv = NULL;
        int64_t offset = 0;
        /* Int/Long/Reference/Boolean 系列：args = obj, offset, ... */
        objv = &args[0];
        offset = args[1].ldata;
        Obj *tarr = (objv->kind == VAL_REF) ? heap_get(vm, objv->data) : NULL;
        if (tarr && (obj_is_ref_array(tarr->kind) || obj_is_prim_array(tarr->kind))) {
            int64_t idx = offset;
            if (idx < 0 || idx >= tarr->length) {
                Value z; memset(&z, 0, sizeof(z));
                return push_typed_result(f, ret, z);
            }
            if (obj_is_ref_array(tarr->kind)) {
                if (!tarr->refs) { Value z; memset(&z, 0, sizeof(z)); return push_typed_result(f, ret, z); }
                if (is_cas && n >= 4) {
                    int32_t eh = args[2].kind == VAL_REF ? args[2].data : -1;
                    int ok = tarr->refs[idx] == eh;
                    if (ok) tarr->refs[idx] = args[3].kind == VAL_REF ? args[3].data : -1;
                    return push_typed_result(f, ret, v_int(ok ? 1 : 0));
                }
                if (is_and_set && n >= 3) {
                    int32_t oldh = tarr->refs[idx];
                    tarr->refs[idx] = args[2].kind == VAL_REF ? args[2].data : -1;
                    return push_typed_result(f, ret, oldh >= 0 ? v_ref(oldh) : v_null());
                }
                if (is_get) {
                    int32_t h0 = tarr->refs[idx];
                    return push_typed_result(f, ret, h0 >= 0 ? v_ref(h0) : v_null());
                }
                if (is_put && n >= 3) {
                    tarr->refs[idx] = args[2].kind == VAL_REF ? args[2].data : -1;
                    return 0;
                }
            } else if (tarr->kind == OBJ_LONG_ARRAY && tarr->longs) {
                int64_t cur = tarr->longs[idx];
                if (is_cas && n >= 4) {
                    int ok = cur == args[2].ldata;
                    if (ok) tarr->longs[idx] = args[3].ldata;
                    return push_typed_result(f, ret, v_int(ok ? 1 : 0));
                }
                if (is_and_add && n >= 3) { tarr->longs[idx] = cur + args[2].ldata; return push_typed_result(f, ret, v_long(cur)); }
                if (is_and_set && n >= 3) { tarr->longs[idx] = args[2].ldata; return push_typed_result(f, ret, v_long(cur)); }
                if (is_get) return push_typed_result(f, ret, v_long(cur));
                if (is_put && n >= 3) { tarr->longs[idx] = args[2].ldata; return 0; }
            } else if (tarr->kind == OBJ_DOUBLE_ARRAY && tarr->doubles) {
                double cur = tarr->doubles[idx];
                if (is_get) return push_typed_result(f, ret, v_double(cur));
                if (is_put && n >= 3) { tarr->doubles[idx] = args[2].ddata; return 0; }
            } else if (tarr->kind == OBJ_FLOAT_ARRAY && tarr->floats) {
                float cur = tarr->floats[idx];
                if (is_get) return push_typed_result(f, ret, v_float(cur));
                if (is_put && n >= 3) { tarr->floats[idx] = (float)args[2].ddata; return 0; }
            } else if (tarr->ints) {
                int32_t cur = tarr->ints[idx];
                if (is_cas && n >= 4) {
                    int ok = cur == args[2].data;
                    if (ok) tarr->ints[idx] = args[3].data;
                    return push_typed_result(f, ret, v_int(ok ? 1 : 0));
                }
                if (is_and_add && n >= 3) { tarr->ints[idx] = cur + args[2].data; return push_typed_result(f, ret, v_int(cur)); }
                if (is_and_set && n >= 3) { tarr->ints[idx] = args[2].data; return push_typed_result(f, ret, v_int(cur)); }
                if (is_and_bitwise && n >= 3) {
                    int32_t nv = cur;
                    if (strstr(name, "Or")) nv = cur | args[2].data;
                    else if (strstr(name, "And")) nv = cur & args[2].data;
                    else nv = cur ^ args[2].data;
                    tarr->ints[idx] = nv;
                    return push_typed_result(f, ret, v_int(cur));
                }
                if (is_get) return push_typed_result(f, ret, v_int(cur));
                if (is_put && n >= 3) { tarr->ints[idx] = args[2].data; return 0; }
            }
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, ret, z);
        }
        const char *field = unsafe_token_field(offset);
        if (!field) {
            if (getenv("CSG_DEBUG_UNSAFE"))
                fprintf(stderr, "csgv: Unsafe.%s bad offset %lld\n", name,
                        (long long)offset);
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, ret, z);
        }
        Obj *target = NULL; int si = -1; const char *fdesc = NULL;
        if (obj_field_access(vm, objv, field, &target, &si, &fdesc) != 0) {
            fprintf(stderr, "csgv: Unsafe target field %s not found\n", field);
            return -1;
        }
        if (is_cas && n >= 4) {
            Value cur = inst_slot_load(target, si);
            int ok = value_equals_for_value(&cur, fdesc, &args[2]);
            if (ok) inst_slot_store(target, si, &args[3]);
            return push_typed_result(f, ret, v_int(ok ? 1 : 0));
        }
        if (is_and_add && n >= 3) {
            Value old = inst_slot_load(target, si);
            if (fdesc && fdesc[0] == 'J') {
                inst_slot_set_long(target, si, old.ldata + args[2].ldata);
            } else {
                inst_slot_set_int(target, si, old.data + args[2].data);
            }
            return push_typed_result(f, ret, old);
        }
        if (is_and_set && n >= 3) {
            Value old = inst_slot_load(target, si);
            inst_slot_store(target, si, &args[2]);
            return push_typed_result(f, ret, old);
        }
        if (is_and_bitwise && n >= 3) {
            Value old = inst_slot_load(target, si);
            int is_or = strstr(name, "Or") != NULL, is_and = strstr(name, "And") != NULL;
            if (fdesc && fdesc[0] == 'J') {
                int64_t cur = old.ldata;
                if (is_or) cur |= args[2].ldata;
                else if (is_and) cur &= args[2].ldata;
                else cur ^= args[2].ldata;
                inst_slot_set_long(target, si, cur);
            } else {
                int32_t cur = old.data;
                if (is_or) cur |= args[2].data;
                else if (is_and) cur &= args[2].data;
                else cur ^= args[2].data;
                inst_slot_set_int(target, si, cur);
            }
            return push_typed_result(f, ret, old);
        }
        if (is_get) return push_typed_result(f, ret, inst_slot_load(target, si));
        if (is_put && n >= 3) {
            inst_slot_store(target, si, &args[2]);
            return 0;
        }
    }
    if (getenv("CSG_DEBUG_UNSAFE"))
        fprintf(stderr, "csgv: unhandled Unsafe.%s%s\n", name, desc);
    Value z; memset(&z, 0, sizeof(z));
    return push_typed_result(f, ret, z);
}


static char **g_appp_keys;
static char **g_appp_vals;
static int g_appp_n;
static char *dup_cstr_plain(const char *s) {
    size_t n = strlen(s) + 1; char *d = malloc(n); if (d) memcpy(d, s, n); return d;
}
void load_app_properties(const char *classpath) {
    if (!classpath || !classpath[0] || g_appp_n > 0) return;
    for (int pass = 0; pass < 2; pass++) {
        const char *fname = pass == 0 ? "application.properties" : "application.properties";
        (void)fname;
        break;
    }
    char cpbuf[4096]; snprintf(cpbuf, sizeof(cpbuf), "%s", classpath);
    char *cur = cpbuf;
    while (cur && *cur) {
        char *sep = strchr(cur, ';'); if (sep) *sep = 0;
        char *ent = cur; cur = sep ? sep + 1 : NULL;
        if (!ent[0] || strstr(ent, ".jar")) continue;
        char fp[1536]; snprintf(fp, sizeof(fp), "%s/application.properties", ent);
        FILE *f = fopen(fp, "rb"); if (!f) continue;
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            char *s = line; while (*s == ' ' || *s == '\t') s++;
            if (*s == '#' || *s == '!' || *s == '\r' || *s == '\n' || !*s) continue;
            char *eq = strchr(s, '='); if (!eq) eq = strchr(s, ':');
            if (!eq) continue;
            *eq = 0;
            char *ke = eq - 1; while (ke >= s && (*ke == ' ' || *ke == '\t')) *ke-- = 0;
            char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
            char *ve = v + strlen(v); while (ve > v && (ve[-1] == '\r' || ve[-1] == '\n' || ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
            char **tk = realloc(g_appp_keys, (size_t)(g_appp_n + 1) * sizeof(char *));
            char **tv = realloc(g_appp_vals, (size_t)(g_appp_n + 1) * sizeof(char *));
            if (!tk || !tv) break;
            g_appp_keys = tk; g_appp_vals = tv;
            g_appp_keys[g_appp_n] = dup_cstr_plain(s);
            g_appp_vals[g_appp_n] = dup_cstr_plain(v);
            g_appp_n++;
        }
        fclose(f);
    }
    /* 目录未找到（例如 csgv -jar 的 Boot fat jar）：从 classpath 资源中读取
       BOOT-INF/classes/application.properties 或嵌套 jar 内资源。 */
    if (g_appp_n == 0) {
        uint8_t *pbuf = NULL; size_t plen = 0;
        if (cp_read_resource(classpath, "application.properties", &pbuf, &plen) == 0 && pbuf) {
            char *p = (char *)pbuf;
            while (p && *p) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = 0;
                char *s = p;
                while (*s == ' ' || *s == '\t') s++;
                if (*s && *s != '#' && *s != '!' && *s != '\r') {
                    char *eq = strchr(s, '='); if (!eq) eq = strchr(s, ':');
                    if (eq) {
                        *eq = 0;
                        char *ke = eq - 1; while (ke >= s && (*ke == ' ' || *ke == '\t')) *ke-- = 0;
                        char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
                        char *ve = v + strlen(v);
                        while (ve > v && (ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
                        char **tk = realloc(g_appp_keys, (size_t)(g_appp_n + 1) * sizeof(char *));
                        char **tv = realloc(g_appp_vals, (size_t)(g_appp_n + 1) * sizeof(char *));
                        if (!tk || !tv) break;
                        g_appp_keys = tk; g_appp_vals = tv;
                        g_appp_keys[g_appp_n] = dup_cstr_plain(s);
                        g_appp_vals[g_appp_n] = dup_cstr_plain(v);
                        g_appp_n++;
                    }
                }
                p = nl ? nl + 1 : NULL;
            }
            free(pbuf);
        }
    }
}
#define VM_DYN_SYSPROP_MAX 128
static char *g_dynsp_keys[VM_DYN_SYSPROP_MAX];
static char *g_dynsp_vals[VM_DYN_SYSPROP_MAX];
static int g_dynsp_n = 0;
static const char *vm_dynsysprop_get(const char *key) {
    if (!key) return NULL;
    for (int i = 0; i < g_dynsp_n; i++)
        if (g_dynsp_keys[i] && strcmp(g_dynsp_keys[i], key) == 0) return g_dynsp_vals[i];
    return NULL;
}
static void vm_dynsysprop_set(const char *key, const char *val) {
    if (!key) return;
    for (int i = 0; i < g_dynsp_n; i++) {
        if (g_dynsp_keys[i] && strcmp(g_dynsp_keys[i], key) == 0) {
            free(g_dynsp_vals[i]);
            g_dynsp_vals[i] = val ? dup_cstr_plain(val) : NULL;
            return;
        }
    }
    if (g_dynsp_n >= VM_DYN_SYSPROP_MAX) return;
    g_dynsp_keys[g_dynsp_n] = dup_cstr_plain(key);
    g_dynsp_vals[g_dynsp_n] = val ? dup_cstr_plain(val) : NULL;
    g_dynsp_n++;
}
const char *vm_sysprop(const char *key) {
    if (!key) return NULL;
    const char *dyn = vm_dynsysprop_get(key);
    if (dyn) return dyn;
    if (strcmp(key, "slf4j.provider") == 0) return "ch.qos.logback.classic.spi.LogbackServiceProvider";
    if (strcmp(key, "jdk.net.usePlainSocketImpl") == 0) return "true";
    if (strcmp(key, "line.separator") == 0) return "\n";
    if (strcmp(key, "file.separator") == 0) return "\\";
    if (strcmp(key, "path.separator") == 0) return ";";
    if (strcmp(key, "file.encoding") == 0) return "UTF-8";
    if (strcmp(key, "sun.jnu.encoding") == 0) return "UTF-8";
    if (strcmp(key, "sun.stdout.encoding") == 0) return "UTF-8";
    if (strcmp(key, "sun.stderr.encoding") == 0) return "UTF-8";
    /* csgv 没有 Netty 原生传输（epoll/kqueue/io_uring）的 JNI 库：强制走 NIO，
     * 否则 Epoll.isAvailable() 因 native 桩返回成功而误判可用，导致事件循环永不工作。 */
    if (strcmp(key, "io.netty.transport.noNative") == 0) return "true";
    /* VM 轻量 Selector 没有 sun.nio.ch.SelectorImpl 的 selectedKeys 字段，Netty 的
     * SelectedSelectionKeySet 反射替换会让就绪事件永远读不到。 */
    if (strcmp(key, "io.netty.noKeySetOptimization") == 0) return "true";
    if (strcmp(key, "os.name") == 0) return "Windows 10";
    if (strcmp(key, "os.version") == 0) return "10.0";
    if (strcmp(key, "os.arch") == 0) return "amd64";
    if (strcmp(key, "java.version") == 0) return "17.0.20.1";
    if (strcmp(key, "java.version.date") == 0) return "2026-01-20";
    if (strcmp(key, "java.specification.version") == 0) return "17";
    if (strcmp(key, "java.vendor") == 0) return "Amazon.com Inc.";
    if (strcmp(key, "java.vendor.version") == 0) return "Corretto-17.0.20.10.1";
    if (strcmp(key, "java.runtime.name") == 0) return "OpenJDK Runtime Environment";
    if (strcmp(key, "java.runtime.version") == 0) return "17.0.20+10-LTS";
    if (strcmp(key, "java.vm.name") == 0) return "OpenJDK 64-Bit Server VM";
    if (strcmp(key, "java.vm.version") == 0) return "17.0.20+10-LTS";
    if (strcmp(key, "java.vm.vendor") == 0) return "Amazon.com Inc.";
    if (strcmp(key, "java.vm.info") == 0) return "mixed mode, sharing";
    if (strcmp(key, "java.vm.specification.name") == 0) return "Java Virtual Machine Specification";
    if (strcmp(key, "java.vm.specification.version") == 0) return "17";
    if (strcmp(key, "java.vm.specification.vendor") == 0) return "Oracle Corporation";
    if (strcmp(key, "java.specification.name") == 0) return "Java Platform API Specification";
    if (strcmp(key, "java.specification.vendor") == 0) return "Oracle Corporation";
    if (strcmp(key, "java.class.version") == 0) return "61.0";
    if (strcmp(key, "jdk.debug") == 0) return "release";
    if (strcmp(key, "java.home") == 0) {
        const char *h = getenv("CSG_JDK17");
        if (h && h[0]) return h;
        h = getenv("JAVA_HOME");
        if (h && h[0]) return h;
        return "C:\\Program Files\\Amazon Corretto\\jdk17.0.20_10";
    }
    if (strcmp(key, "user.language") == 0 || strcmp(key, "user.language.format") == 0 || strcmp(key, "user.language.display") == 0) return "en";
    if (strcmp(key, "user.country") == 0 || strcmp(key, "user.country.format") == 0 || strcmp(key, "user.country.display") == 0) return "US";
    if (strcmp(key, "user.script") == 0 || strcmp(key, "user.variant") == 0 || strcmp(key, "user.extensions") == 0) return "";
    if (strcmp(key, "java.class.path") == 0) return ".";
    if (strcmp(key, "java.library.path") == 0) return ".";
    if (strcmp(key, "user.dir") == 0) {
        static char cwd_buf[1024];
        if (!cwd_buf[0]) {
#if defined(_WIN32) || defined(__CYGWIN__)
            /* Cygwin getcwd 返回 /cygdrive/...，JDK 的 WindowsFileSystem 只接受
               Windows 绝对路径（D:\...）：用 Win32 API 取本机格式当前目录 */
            DWORD len = GetCurrentDirectoryA((DWORD)sizeof(cwd_buf), cwd_buf);
            if (len == 0 || len >= sizeof(cwd_buf)) cwd_buf[0] = 0;
#else
            if (!getcwd(cwd_buf, sizeof(cwd_buf))) cwd_buf[0] = 0;
#endif
        }
        if (cwd_buf[0]) return cwd_buf;
        return "D:\\csgvm";
    }
    if (strcmp(key, "user.home") == 0) {
        const char *h = getenv("USERPROFILE");
        return h ? h : "C:\\Users\\eason";
    }
    if (strcmp(key, "user.name") == 0) {
        const char *u = getenv("USERNAME");
        return u ? u : "eason";
    }
    if (strcmp(key, "java.io.tmpdir") == 0) {
        const char *t = getenv("TEMP");
        return t ? t : "C:\\Windows\\Temp";
    }
    if (strcmp(key, "native.encoding") == 0) return "UTF-8";
    if (strcmp(key, "stdout.encoding") == 0 || strcmp(key, "stderr.encoding") == 0)
        return "UTF-8";
    if (strcmp(key, "java.awt.headless") == 0) return "true";
    if (strcmp(key, "io.netty.noUnsafe") == 0) return "true";
    if (strcmp(key, "io.netty.noPreferDirect") == 0) return "true";
    if (strcmp(key, "sun.java.command") == 0) return "demo.R1Application";
    for (int pi = 0; pi < g_appp_n; pi++)
        if (g_appp_keys[pi] && strcmp(g_appp_keys[pi], key) == 0) return g_appp_vals[pi];
    return NULL;
}

/* java/lang/System 静态方法子操作编号：调用点首次按 name 归类一次缓存到
   CpMethodRes.pad1，后续直接按编号分支，不再每次逐条 strcmp name。 */
enum {
    SYSOP_GETPROPERTY = 1, SYSOP_SETPROPERTY, SYSOP_CLEARPROPERTY, SYSOP_LINESEP,
    SYSOP_GETENV, SYSOP_CURRENTTIMEMILLIS, SYSOP_NANOTIME, SYSOP_IDENTITYHASH,
    SYSOP_ARRAYCOPY, SYSOP_EXIT, SYSOP_GC, SYSOP_GETLOGGER, SYSOP_FALLBACK
};

static uint8_t system_op_classify(const char *name) {
    if (!name) return SYSOP_FALLBACK;
    switch (name[0]) {
        case 'g':
            if (strcmp(name, "getProperty") == 0) return SYSOP_GETPROPERTY;
            if (strcmp(name, "getenv") == 0) return SYSOP_GETENV;
            if (strcmp(name, "gc") == 0) return SYSOP_GC;
            if (strcmp(name, "getLogger") == 0) return SYSOP_GETLOGGER;
            break;
        case 's':
            if (strcmp(name, "setProperty") == 0) return SYSOP_SETPROPERTY;
            break;
        case 'c':
            if (strcmp(name, "clearProperty") == 0) return SYSOP_CLEARPROPERTY;
            if (strcmp(name, "currentTimeMillis") == 0) return SYSOP_CURRENTTIMEMILLIS;
            break;
        case 'l':
            if (strcmp(name, "lineSeparator") == 0) return SYSOP_LINESEP;
            break;
        case 'n':
            if (strcmp(name, "nanoTime") == 0) return SYSOP_NANOTIME;
            break;
        case 'i':
            if (strcmp(name, "identityHashCode") == 0) return SYSOP_IDENTITYHASH;
            break;
        case 'a':
            if (strcmp(name, "arraycopy") == 0) return SYSOP_ARRAYCOPY;
            break;
        case 'e':
            if (strcmp(name, "exit") == 0) return SYSOP_EXIT;
            break;
        case 'r':
            if (strcmp(name, "runFinalization") == 0) return SYSOP_GC;
            break;
        default:
            break;
    }
    return SYSOP_FALLBACK;
}

int system_static_invoke(Vm *vm, Frame *f, const char *name,
                                const char *desc, int argc, uint32_t at, uint8_t *tagp) {
    (void)at;
    uint8_t tag = tagp ? *tagp : 0;
    if (tag == 0) {
        tag = system_op_classify(name);
        if (tagp) *tagp = tag;
    }
    if (tag == SYSOP_GETPROPERTY) {
        Value args[4];
        int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return -1;
        const char *key = value_as_string(vm, &args[0]);
        const char *val = vm_sysprop(key);
        if (!val && n >= 2) {
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = args[1];
            return 0;
        }
        if (!val) { return push_typed_result(f, desc_ret_type(desc), v_null()); }
        int sh = string_alloc(vm, val, strlen(val));
        if (sh < 0) return -1;
        return push_typed_result(f, desc_ret_type(desc), v_ref(sh));
    }
    if (tag == SYSOP_SETPROPERTY) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n < 2) return -1;
        const char *key = value_as_string(vm, &args[0]);
        const char *val = value_as_string(vm, &args[1]);
        const char *old = vm_sysprop(key);
        int oldsh = -1;
        if (old) oldsh = string_alloc(vm, old, strlen(old));
        vm_dynsysprop_set(key, val);
        if (oldsh < 0) return push_typed_result(f, desc_ret_type(desc), v_null());
        return push_typed_result(f, desc_ret_type(desc), v_ref(oldsh));
    }
    if (tag == SYSOP_CLEARPROPERTY) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return -1;
        const char *key = value_as_string(vm, &args[0]);
        const char *old = vm_sysprop(key);
        int oldsh = -1;
        if (old) oldsh = string_alloc(vm, old, strlen(old));
        vm_dynsysprop_set(key, NULL);
        if (oldsh < 0) return push_typed_result(f, desc_ret_type(desc), v_null());
        return push_typed_result(f, desc_ret_type(desc), v_ref(oldsh));
    }
    if (tag == SYSOP_LINESEP) {
        int sh = string_alloc(vm, "\n", 1);
        if (sh < 0) return -1;
        return push_typed_result(f, desc_ret_type(desc), v_ref(sh));
    }
    if (tag == SYSOP_GETENV) {
        Value args[4];
        int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
        if (n >= 1) {
            const char *key = value_as_string(vm, &args[0]);
            const char *val = key ? csg_getenv_cached(key) : NULL;
            if (val) {
                int sh = string_alloc(vm, val, strlen(val));
                if (sh < 0) return -1;
                return push_typed_result(f, desc_ret_type(desc), v_ref(sh));
            }
        }
        return push_typed_result(f, desc_ret_type(desc), v_null());
    }
    if (tag == SYSOP_CURRENTTIMEMILLIS) {
#if defined(_WIN32) || defined(__CYGWIN__)
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        int64_t t = ((int64_t)ft.dwHighDateTime << 32) | (int64_t)ft.dwLowDateTime;
        return push_typed_result(f, 'J', v_long((t - 116444736000000000LL) / 10000LL));
#else
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        return push_typed_result(f, 'J', v_long((int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL));
#endif
    }
    if (tag == SYSOP_NANOTIME) {
        /* 必须是真正的纳秒级单调时钟。此前用 time(NULL)*1e9 只有 1 秒精度：
           JDK 的 SeedGenerator$ThreadedSeedGenerator.run 靠 nanoTime 测量 250ms 自旋窗口，
           秒级精度会让该循环白转近 1 秒（上亿条字节码），把主线程和 Druid CreateConnectionThread 饿死。 */
#if defined(_WIN32) || defined(__CYGWIN__)
        static LARGE_INTEGER s_freq;
        if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        int64_t sec = now.QuadPart / s_freq.QuadPart;
        int64_t rem = now.QuadPart % s_freq.QuadPart;
        int64_t ns = sec * 1000000000LL + (rem * 1000000000LL) / s_freq.QuadPart;
        return push_typed_result(f, 'J', v_long(ns));
#else
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return push_typed_result(f, 'J', v_long((int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec));
#endif
    }
    if (tag == SYSOP_IDENTITYHASH) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
        int32_t h = (n >= 1 && args[0].kind == VAL_REF) ? (int32_t)(args[0].data + 1) : 0;
        return push_typed_result(f, 'I', v_int(h));
    }
    if (tag == SYSOP_ARRAYCOPY) {
        Value args[8]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n != 5) return -1;
        if (args[0].kind != VAL_REF || args[2].kind != VAL_REF) return -1;
        Obj *src = heap_get(vm, args[0].data);
        Obj *dst = heap_get(vm, args[2].data);
        if (!src || !dst) return -1;
        int32_t sp = (int32_t)args[1].data, dp = (int32_t)args[3].data,
                len = (int32_t)args[4].data;
        if (sp < 0 || dp < 0 || len < 0 || sp + len > src->length || dp + len > dst->length)
            return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/IndexOutOfBoundsException"), at);
        if (obj_is_prim_array(src->kind) || obj_is_ref_array(src->kind)) {
            if (src->kind != dst->kind && !(obj_is_ref_array(src->kind) && obj_is_ref_array(dst->kind))) {
                fprintf(stderr, "csgv: System.arraycopy type mismatch\n");
                return -1;
            }
            if (getenv("CSG_DEBUG_NIO") && dst->kind == OBJ_BYTE_ARRAY && dst->length >= 2048 && len > 0) {
            int _p0 = 0;
            for (int _i = 0; _i < len && _i < 16; _i++) { unsigned char _c = (unsigned char)((int32_t*)src->ints)[sp + _i]; if (_c >= 32 && _c < 127) _p0 = (_p0 << 8) | _c; }
            fprintf(stderr, "[nio-stage] arraycopy dst=%d len=%d sp=%d dp=%d first=%.16s\n", args[2].data, len, sp, dp, (char*)(src->ints + sp));
            fflush(stderr);
        }
        if (src->kind == OBJ_LONG_ARRAY && src->longs && dst->longs)
                memmove(dst->longs + dp, src->longs + sp, (size_t)len * sizeof(int64_t));
            else if (src->kind == OBJ_FLOAT_ARRAY && src->floats && dst->floats)
                memmove(dst->floats + dp, src->floats + sp, (size_t)len * sizeof(float));
            else if (src->kind == OBJ_DOUBLE_ARRAY && src->doubles && dst->doubles)
                memmove(dst->doubles + dp, src->doubles + sp, (size_t)len * sizeof(double));
            else if (obj_is_ref_array(src->kind) && src->refs && dst->refs)
                memmove(dst->refs + dp, src->refs + sp, (size_t)len * sizeof(int32_t));
            else if (src->ints && dst->ints)
                memmove(dst->ints + dp, src->ints + sp, (size_t)len * sizeof(int32_t));
        } else return -1;
        return 0;
    }
    if (tag == SYSOP_EXIT) {
        Value args[4]; int n = 0;
        pop_method_args(f, desc, args, &n);
        int exit_code = n >= 1 ? (int)args[0].data : 0;
        if (getenv("CSG_DEBUG_EXIT")) {
            fprintf(stderr, "[java-exit] code=%d fc=%d\n", exit_code, vm->frame_count);
            for (int _xdi = vm->frame_count - 1; _xdi >= 0 && _xdi >= vm->frame_count - 18; _xdi--) {
                Frame *_xf = &vm->frames[_xdi];
                const char *_xcn = (_xf->owner && _xf->owner->name) ? _xf->owner->name : "?";
                const char *_xmn = (_xf->method && _xf->clazz) ? cf_utf8(_xf->clazz, _xf->method->name_index) : "?";
                fprintf(stderr, "    #%s.%s pc=%u\n", _xcn, _xmn ? _xmn : "?", _xf->pc);
            }
            fflush(stderr);
        }
        exit(exit_code);
    }
    if (tag == SYSOP_GC) return 0;
    if (tag == SYSOP_GETLOGGER) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
        int lh = alloc_fake_instance(vm, "java/lang/System$Logger");
        if (lh < 0) return push_typed_result(f, 'L', v_null());
        return push_typed_result(f, 'L', v_ref(lh));
    }
    {
        Value args[8]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
    }
    if (getenv("CSG_DEBUG_SYS"))
        fprintf(stderr, "csgv: unhandled System.%s%s\n", name, desc);
    return push_typed_result(f, desc_ret_type(desc), v_null());
}

