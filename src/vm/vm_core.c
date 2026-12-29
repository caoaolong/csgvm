#include "vm_internal.h"
#include "csit.h"

/* 启动剖析开关（CSG_PROF=1）：解释循环里做热点方法采样与周期快照 */
int g_prof_on = -1;
double g_prof_last_mark_ms = 0.0;
/* Windows CRT 的 getenv 每次都加锁并线性扫描整个环境块，而解释器热路径（invoke 慢路径、
 * 异常分派等）上有大量调试开关检查。VM 运行期间从不修改环境变量，因此按键内容缓存首次
 * 查询结果；键按内容比较，System.getenv(动态键) 也能正确命中。 */
#define CSG_ENV_CACHE_CAP 1024
typedef struct
{
    char *volatile key;
    char *val;
    unsigned hash;
} CsgEnvEntry;
static CsgEnvEntry g_env_cache[CSG_ENV_CACHE_CAP];
static volatile long g_env_cache_lock = 0;

static char *csg_env_dup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

char *csg_getenv_cached(const char *name)
{
    if (!name)
        return NULL;
    unsigned h = 2166136261u;
    for (const char *p = name; *p; p++)
    {
        h ^= (unsigned char)*p;
        h *= 16777619u;
    }
    unsigned start = h & (CSG_ENV_CACHE_CAP - 1);
    for (unsigned n = 0, i = start; n < CSG_ENV_CACHE_CAP; n++, i = (i + 1) & (CSG_ENV_CACHE_CAP - 1))
    {
        CsgEnvEntry *e = &g_env_cache[i];
        char *k = e->key;
        if (!k)
            break;
        if (e->hash == h && strcmp(k, name) == 0)
            return e->val;
    }
    char *v = (getenv)(name);
    while (__sync_lock_test_and_set(&g_env_cache_lock, 1))
    {
    }
    char *res = v;
    for (unsigned n = 0, i = start; n < CSG_ENV_CACHE_CAP; n++, i = (i + 1) & (CSG_ENV_CACHE_CAP - 1))
    {
        CsgEnvEntry *e = &g_env_cache[i];
        if (e->key)
        {
            if (e->hash == h && strcmp(e->key, name) == 0)
            {
                res = e->val;
                break;
            }
            continue;
        }
        char *kd = csg_env_dup(name);
        char *vd = v ? csg_env_dup(v) : NULL;
        if (!kd || (v && !vd))
        {
            free(kd);
            free(vd);
            break;
        }
        e->val = vd;
        e->hash = h;
        __sync_synchronize();
        e->key = kd;
        res = vd;
        break;
    }
    __sync_lock_release(&g_env_cache_lock);
    return res;
}
extern CsgvThreadState *g_threads;
void frame_release(Frame *f)
{
    if (!f)
        return;
    if (!f->pooled)
    {
        free(f->locals);
        free(f->stack);
    }
    f->locals = NULL;
    f->stack = NULL;
    f->locals_cap = 0;
    f->stack_cap = 0;
    f->pooled = 0;
}

/* 按 Code 属性的 max_stack / max_locals 建槽；失败时 nf 已清空指针 */
static inline int frame_slot_round(int n);

int frame_alloc_slots(Frame *f, const MethodInfo *m)
{
    if (!f || !m)
        return -1;
    f->pooled = 0;
    /* 按帧槽缓存的容量级取整，归还后可被同级任意方法复用 */
    int sc = frame_slot_round((int)m->max_stack);
    int lc = frame_slot_round((int)m->max_locals);
    f->stack_cap = sc;
    f->locals_cap = lc;
    f->stack = NULL;
    f->locals = NULL;
    if (f->stack_cap > 0)
    {
        f->stack = malloc((size_t)f->stack_cap * sizeof(Value));
        if (!f->stack)
        {
            fprintf(stderr, "csgv: out of memory allocating operand stack\n");
            return -1;
        }
    }
    if (f->locals_cap > 0)
    {
        f->locals = calloc((size_t)f->locals_cap, sizeof(Value));
        if (!f->locals)
        {
            free(f->stack);
            f->stack = NULL;
            f->stack_cap = 0;
            fprintf(stderr, "csgv: out of memory allocating locals\n");
            return -1;
        }
    }
    return 0;
}

void format_finite_float(char *buf, size_t n, double x)
{
    if (isnan(x))
    {
        snprintf(buf, n, "NaN");
    }
    else if (isinf(x))
    {
        snprintf(buf, n, "%sInfinity", x < 0 ? "-" : "");
    }
    else if (x == trunc(x) && fabs(x) < 1.0e7)
    {
        snprintf(buf, n, "%.1f", x);
    }
    else
    {
        snprintf(buf, n, "%.9g", x);
    }
}

void print_float(float x)
{
    char buf[64];
    format_finite_float(buf, sizeof(buf), (double)x);
    printf("%s\n", buf);
}

void print_double(double x)
{
    char buf[64];
    format_finite_float(buf, sizeof(buf), x);
    printf("%s\n", buf);
}

int cp_res_ensure(LoadedClass *lc, uint32_t need)
{
    if (!lc || need == 0)
        return 0;
    if (lc->cp_res_cap >= (int)need)
        return 1;
    int ncap = lc->cp_res_cap > 0 ? lc->cp_res_cap : 64;
    while (ncap < (int)need)
        ncap *= 2;
    CpFieldRes *nf = (CpFieldRes *)realloc(lc->cp_field_res, (size_t)ncap * sizeof(CpFieldRes));
    CpMethodRes *nm = (CpMethodRes *)realloc(lc->cp_method_res, (size_t)ncap * sizeof(CpMethodRes));
    CpClassRes *nc = (CpClassRes *)realloc(lc->cp_class_res, (size_t)ncap * sizeof(CpClassRes));
    if (!nf || !nm || !nc)
        return 0;
    int old = lc->cp_res_cap;
    lc->cp_field_res = nf;
    lc->cp_method_res = nm;
    lc->cp_class_res = nc;
    memset(nf + old, 0, (size_t)(ncap - old) * sizeof(CpFieldRes));
    memset(nm + old, 0, (size_t)(ncap - old) * sizeof(CpMethodRes));
    memset(nc + old, 0, (size_t)(ncap - old) * sizeof(CpClassRes));
    lc->cp_res_cap = ncap;
    return 1;
}

void cp_field_fill(LoadedClass *lc, uint16_t idx, LoadedClass *decl,
                   int slot, int is_static, char kind)
{
    CpFieldRes *r = cp_field_slot(lc, idx);
    if (!r || r->state)
        return;
    r->decl = decl;
    r->slot = slot;
    r->is_static = (uint8_t)(is_static ? 1 : 0);
    r->kind = (uint8_t)kind;
    r->state = 1;
}

void *vm_arena_alloc(Vm *vm, size_t bytes)
{
    if (!vm || bytes == 0)
        return NULL;
    size_t aligned = (bytes + 7u) & ~(size_t)7u;
    VmArenaChunk *c = vm->arena_head;
    if (!c || c->used + aligned > c->cap)
    {
        size_t chunk_cap = (4u * 1024u * 1024u);
        if (aligned > chunk_cap)
            chunk_cap = aligned;
        VmArenaChunk *nc = (VmArenaChunk *)malloc(sizeof(VmArenaChunk) + chunk_cap);
        if (!nc)
            return NULL;
        nc->used = 0;
        nc->cap = chunk_cap;
        nc->next = vm->arena_head;
        vm->arena_head = nc;
        c = nc;
    }
    void *p = (uint8_t *)c->data + c->used;
    c->used += aligned;
    return p;
}

void *vm_arena_calloc(Vm *vm, size_t bytes)
{
    void *p = vm_arena_alloc(vm, bytes);
    if (p)
        memset(p, 0, bytes);
    return p;
}

char *vm_arena_dup_str(Vm *vm, const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1u;
    char *p = (char *)vm_arena_alloc(vm, n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static long g_heap_alloc_by_kind[64];
/* 句柄为连续对象下标，Obj* = heap_base + handle*sizeof(Obj)，不再经过块表两级查找。
   预留 30M 对象（约 3.8GB）虚拟地址，按 4MB 懒提交；pig4cloud 启动期约分配 1600 万对象。 */
#define HEAP_RESERVE_OBJS (30000000u)
#define HEAP_COMMIT_CHUNK_BYTES (4u * 1024u * 1024u)
int heap_alloc(Vm *vm, ObjKind kind)
{
    if ((int)kind >= 0 && (int)kind < 64)
        g_heap_alloc_by_kind[(int)kind]++;
    if (!vm || !vm->heap_base)
    {
        if (!vm)
            return -1;
        if (vm->heap_reserve == 0)
        {
            size_t reserve_bytes = (size_t)HEAP_RESERVE_OBJS * sizeof(Obj);
#ifdef _WIN32
            void *p = VirtualAlloc(NULL, reserve_bytes, MEM_RESERVE, PAGE_NOACCESS);
#else
            void *p = mmap(NULL, reserve_bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p == MAP_FAILED)
                p = NULL;
#endif
            if (!p)
            {
                fprintf(stderr, "csgv: out of memory reserving object heap (%zu MB)\n",
                        reserve_bytes / (1024u * 1024u));
                return -1;
            }
            vm->heap_base = (Obj *)p;
            vm->heap_used = 0;
            vm->heap_committed = 0;
            vm->heap_committed_bytes = 0;
            vm->heap_reserve = HEAP_RESERVE_OBJS;
        }
    }
    uint32_t handle = vm->heap_used;
    uint32_t need = handle + 1u;
    if (need == 0 || need > vm->heap_reserve)
    {
        size_t arena_bytes = 0;
        int arena_chunks = 0;
        for (VmArenaChunk *ac = vm->arena_head; ac; ac = ac->next)
        {
            arena_bytes += ac->cap;
            arena_chunks++;
        }
        fprintf(stderr, "csgv: out of memory in object heap (heap_count=%d used=%uMB arena=%zuMB/%d)\n",
                vm->heap_count,
                (unsigned)(((uint64_t)vm->heap_used * sizeof(Obj)) / (1024u * 1024u)),
                arena_bytes / (1024u * 1024u), arena_chunks);
        fprintf(stderr, "  alloc kinds:");
        for (int k = 0; k < 64; k++)
            if (g_heap_alloc_by_kind[k])
                fprintf(stderr, " %d=%ld", k, g_heap_alloc_by_kind[k]);
        fprintf(stderr, "\n");
        return -1;
    }
    uint64_t need_bytes = (uint64_t)need * sizeof(Obj);
    uint64_t reserve_bytes = (uint64_t)vm->heap_reserve * sizeof(Obj);
    if (need_bytes > vm->heap_committed_bytes)
    {
        uint64_t target64 = (need_bytes + HEAP_COMMIT_CHUNK_BYTES - 1) / HEAP_COMMIT_CHUNK_BYTES * HEAP_COMMIT_CHUNK_BYTES;
        if (target64 > reserve_bytes)
            target64 = reserve_bytes;
        uint32_t target = (uint32_t)target64;
        size_t byte_off = vm->heap_committed_bytes;
        size_t byte_len = (size_t)target - byte_off;
#ifdef _WIN32
        void *q = VirtualAlloc((char *)vm->heap_base + byte_off, byte_len, MEM_COMMIT, PAGE_READWRITE);
#else
        void *q = mprotect((char *)vm->heap_base + byte_off, byte_len, PROT_READ | PROT_WRITE) == 0
                      ? (void *)((char *)vm->heap_base + byte_off)
                      : NULL;
#endif
        if (!q)
        {
            fprintf(stderr, "csgv: out of memory committing object heap at %uMB (need %uMB)\n",
                    vm->heap_committed_bytes / (1024u * 1024u), target / (1024u * 1024u));
            return -1;
        }
        vm->heap_committed_bytes = target;
        vm->heap_committed = (uint32_t)(target / sizeof(Obj));
        /* 末尾不足一个对象的空白不属于任何对象，修正容量向下取整即可 */
    }
    Obj *o = (Obj *)((char *)vm->heap_base + (uint64_t)handle * sizeof(Obj));
    memset(o, 0, sizeof(*o));
    o->kind = (uint8_t)kind;
    if (kind != OBJ_INSTANCE && kind != OBJ_STRING &&
        !obj_is_prim_array((uint8_t)kind) && !obj_is_ref_array((uint8_t)kind))
    {
        o->native_fd = -1;
        o->native_aux = -1;
        o->native_handle = -1;
    }
    vm->heap_used = need;
    vm->heap_count++;
    return (int)handle;
}

void heap_release(Vm *vm)
{
    if (!vm)
        return;
    if (vm->heap_base)
    {
        for (uint32_t off = 0; off + sizeof(Obj) <= ((uint64_t)vm->heap_used * sizeof(Obj)); off += (uint32_t)sizeof(Obj))
        {
            Obj *o = (Obj *)((char *)vm->heap_base + off);
            if (o->text_owned & OBJ_FLAG_TEXT_MALLOC)
                free((char *)o->text);
            /* ints/longs/floats/doubles/refs 共用同一匿名 union 槽位，仅释放一次 */
            if (!(o->text_owned & OBJ_FLAG_DATA_ARENA))
                free(o->ints);
            if (!(o->text_owned & OBJ_FLAG_ELEM_ARENA))
                free(o->elem_cls);
            if (o->kind == OBJ_ANNOTATION && o->anno)
            {
                ObjAnno *an = o->anno;
                for (int k = 0; k < an->n; k++)
                    free(an->keys[k]);
                free(an->keys);
                free(an->tags);
                free(an->refs);
                free(an->ints);
                free(an->dbls);
                free(an);
                o->anno = NULL;
            }
            if (o->native_ptr)
                free(o->native_ptr);
            o->native_ptr = NULL;
        }
#ifdef _WIN32
        VirtualFree(vm->heap_base, 0, MEM_RELEASE);
#else
        munmap(vm->heap_base, (size_t)vm->heap_reserve * sizeof(Obj));
#endif
    }
    vm->heap_base = NULL;
    vm->heap_used = 0;
    vm->heap_committed = 0;
    vm->heap_committed_bytes = 0;
    vm->heap_reserve = 0;
    vm->heap_count = 0;
    VmArenaChunk *ac = vm->arena_head;
    while (ac)
    {
        VmArenaChunk *nx = ac->next;
        free(ac);
        ac = nx;
    }
    vm->arena_head = NULL;
}

int value_as_int(const Value *v, int32_t *out)
{
    if (v->kind != VAL_INT)
    {
        fprintf(stderr, "csgv: expected int value, got %s\n",
                v->kind == VAL_REF ? "reference" : "null");
        return -1;
    }
    *out = v->data;
    return 0;
}

/* 取数组对象并校验类型：null、非数组、元素类型不符分别报错 */
Obj *array_of(Vm *vm, const Value *v, ObjKind want, const char *what)
{
    if (v->kind == VAL_NULL)
    {
        (void)what;
        return NULL;
    }
    Obj *o = heap_get(vm, v->data);
    if (!o)
    {
        fprintf(stderr, "csgv: invalid reference value in %s\n", what);
        return NULL;
    }
    if (o->kind != want)
    {
        fprintf(stderr, "csgv: array type mismatch in %s (got kind=%d want=%d)\n",
                what, (int)o->kind, (int)want);
        return NULL;
    }
    return o;
}

unsigned long csg_exc_dispatch_seq_global = 0;
int csg_last_exc_handler_idx_global = -1;

/* 异常分派跟踪按线程隔离：Windows/Cygwin 下各 Java 线程共享同一 Vm，
   全局计数会被其它线程（Quartz/Druid 后台线程）改写，导致 invoke_method_sync
   误判异常已交给外层处理器。非 Windows 单线程回退到全局变量。 */
unsigned long exc_dispatch_seq_get(void)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->vm)
        return ts->exc_dispatch_seq;
#endif
    return csg_exc_dispatch_seq_global;
}

int exc_last_handler_idx_get(void)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->vm)
        return ts->last_exc_handler_idx;
#endif
    return csg_last_exc_handler_idx_global;
}

static void exc_dispatch_note(int handler_idx)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->vm)
    {
        ts->exc_dispatch_seq++;
        ts->last_exc_handler_idx = handler_idx;
        return;
    }
#endif
    csg_exc_dispatch_seq_global++;
    csg_last_exc_handler_idx_global = handler_idx;
}

/* 参数占用的局部/栈槽数：J 占 2 */
int desc_arg_slots(const char *d)
{
    if (!d)
        return 0;
    const char *p = d;
    if (*p != '(')
    {
        while (*p && *p != '(')
            p++;
        if (*p != '(')
            return 0;
    }
    int slots = 0;
    p++;
    while (*p && *p != ')')
    {
        switch (*p)
        {
        case 'J':
        case 'D':
            slots += 2;
            p++;
            continue;
        case '[':
            while (*p == '[')
                p++;
            if (*p == 'L')
            {
                while (*p && *p != ';')
                    p++;
                if (*p == ';')
                    p++;
            }
            else if (*p)
            {
                p++;
            }
            slots += 1;
            continue;
        case 'L':
            while (*p && *p != ';')
                p++;
            if (*p == ';')
                p++;
            slots += 1;
            continue;
        case 'V':
            p++;
            continue;
        default:
            p++;
            slots += 1;
            continue;
        }
    }
    return slots;
}

/* 类别 2：long / double 占两槽 */
int desc_is_wide(const char *desc)
{
    return desc && (desc[0] == 'J' || desc[0] == 'D');
}

int desc_slot_width(const char *desc)
{
    return desc_is_wide(desc) ? 2 : 1;
}

int branch_cond(uint8_t op, int32_t a, int32_t b)
{
    switch (op)
    {
    case 0x99:
        return a == 0;
    case 0x9a:
        return a != 0;
    case 0x9b:
        return a < 0;
    case 0x9c:
        return a >= 0;
    case 0x9d:
        return a > 0;
    case 0x9e:
        return a <= 0;
    case 0x9f:
        return a == b;
    case 0xa0:
        return a != b;
    case 0xa1:
        return a < b;
    case 0xa2:
        return a >= b;
    case 0xa3:
        return a > b;
    case 0xa4:
        return a <= b;
    default:
        return 0;
    }
}

int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc);
int value_instanceof(Vm *vm, const Value *val, const char *target);
static LoadedClass *iface_at(Vm *vm, LoadedClass *lc, int i);
static const char *cp_class_utf8(const ClassFile *cf, uint16_t index);
void frame_leave_sync(Vm *vm, Frame *f);
void frame_pop(Vm *vm, Frame *f);

Value vm_alloc_exception(Vm *vm, const char *class_name)
{
    if (!vm || !vm->loader || !class_name)
        return v_null();
    LoadedClass *lc = cl_load(vm->loader, class_name);
    if (!lc)
        return v_null();
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0)
        return v_null();
    (*heap_at(vm, h)).inst_class = lc;
    if (init_instance_slots(vm, &(*heap_at(vm, h)), lc) != 0)
        return v_null();
    return v_ref(h);
}

int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc)
{
    uint32_t pc = throw_pc;
    if (exc.kind == VAL_REF)
    {
        Obj *neo = heap_get(vm, exc.data);
        if (getenv("CSG_NPE") && neo && neo->inst_class && (strstr(neo->inst_class->name, "NullPointerException") || strstr(neo->inst_class->name, "ClassCastException") || strstr(neo->inst_class->name, "IllegalArgumentException")))
        {
            fprintf(stderr, "[NPE] frames=%d\n", vm->frame_count);
            for (int fi = vm->frame_count - 1, c = 0; fi >= 0 && c < 16; fi--, c++)
            {
                Frame *ff = &vm->frames[fi];
                const char *cn = "?";
                if (ff->clazz && ff->clazz->this_class < ff->clazz->cp_count)
                {
                    uint16_t ni = ff->clazz->cp[ff->clazz->this_class].u.class_ref.name_index;
                    cn = cf_utf8(ff->clazz, ni);
                }
                const char *_mn = "?";
                if (ff->clazz && ff->method)
                {
                    const char *_t = cf_utf8(ff->clazz, ff->method->name_index);
                    if (_t)
                        _mn = _t;
                }
                fprintf(stderr, "  #%s.%s pc=%d sp=%d\n", cn ? cn : "?", _mn, (int)ff->pc, ff->sp);
            }
        }
    }
    {
        const char *key = getenv("CSG_THROW_KEY");
        if (key && exc.kind == VAL_REF)
        {
            Obj *keo = heap_get(vm, exc.data);
            const char *ken = (keo && keo->inst_class && keo->inst_class->name) ? keo->inst_class->name : "";
            if (strstr(ken, key))
            {
                fprintf(stderr, "[throw-key] %s pc=%u frames=%d\n", ken, throw_pc, vm->frame_count);
                Value mv = obj_field_value_any(vm, keo, "detailMessage");
                if (mv.kind == VAL_REF)
                {
                    const char *ms = value_as_string(vm, &mv);
                    if (ms)
                        fprintf(stderr, "    msg=%s\n", ms);
                }
                for (int di = vm->frame_count - 1, c = 0; di >= 0 && c < 14; di--, c++)
                {
                    Frame *df = &vm->frames[di];
                    const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
                    const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
                    fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
                }
            }
        }
    }
    if (getenv("CSG_THROW"))
    {
        const char *en0 = "?";
        if (exc.kind == VAL_REF)
        {
            Obj *eo0 = heap_get(vm, exc.data);
            if (eo0 && eo0->inst_class && eo0->inst_class->name)
                en0 = eo0->inst_class->name;
        }
        fprintf(stderr, "[throw] %s pc=%u frames=%d\n", en0, throw_pc, vm->frame_count);
        if (exc.kind == VAL_REF)
        {
            Obj *eo0 = heap_get(vm, exc.data);
            if (eo0 && eo0->inst_class)
            {
                for (int si = 0; si < eo0->slot_count && si < 64; si++)
                {
                    if (inst_slot_kind(eo0, si) == VAL_REF)
                    {
                        int rh = inst_slot_ref(eo0, si);
                        Obj *so = heap_get(vm, rh);
                        if (so && string_is_object(so))
                        {
                            const char *ss = so->text ? so->text : string_text_slow(vm, so);
                            fprintf(stderr, "    msg[%d]=%s\n", si, ss ? ss : "?");
                        }
                    }
                }
                if (strstr(en0, "ConverterNotFoundException"))
                {
                    Value stv = obj_field_value_any(vm, eo0, "sourceType");
                    Value ttv = obj_field_value_any(vm, eo0, "targetType");
                    const char *sn = "?", *tn = "?";
                    if (stv.kind == VAL_REF)
                    {
                        Obj *sdo = heap_get(vm, stv.data);
                        if (sdo && sdo->kind == OBJ_INSTANCE)
                        {
                            Value x = obj_field_value_any(vm, sdo, "type");
                            if (x.kind == VAL_REF)
                            {
                                Obj *co = heap_get(vm, x.data);
                                if (co && co->text)
                                    sn = co->text;
                            }
                        }
                    }
                    if (ttv.kind == VAL_REF)
                    {
                        Obj *tdo = heap_get(vm, ttv.data);
                        if (tdo && tdo->kind == OBJ_INSTANCE)
                        {
                            Value x = obj_field_value_any(vm, tdo, "type");
                            if (x.kind == VAL_REF)
                            {
                                Obj *co = heap_get(vm, x.data);
                                if (co && co->text)
                                    tn = co->text;
                            }
                        }
                    }
                    fprintf(stderr, "    conv-dbg source=%s target=%s\n", sn, tn);
                }
            }
        }
        for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 12; di--)
        {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
            fprintf(stderr, "    #%s.%s pc=%u sp=%d op=%02x\n", dcn, dmn ? dmn : "?", df->pc, df->sp, (df->pc < df->code_len) ? df->code[df->pc] : 0);
        }
    }
    if (getenv("CSG_DEBUG_TOMCAT_EXC") && exc.kind == VAL_REF && vm->frame_count > 0)
    {
        Obj *teo = heap_get(vm, exc.data);
        const char *ten = (teo && teo->inst_class && teo->inst_class->name) ? teo->inst_class->name : "?";
        Frame *ttf = &vm->frames[vm->frame_count - 1];
        const char *tto = (ttf->owner && ttf->owner->name) ? ttf->owner->name : "?";
        const char *ttm = (ttf->method && ttf->clazz) ? cf_utf8(ttf->clazz, ttf->method->name_index) : "?";
        int _expected_lifecycle = (strcmp(tto, "org/apache/catalina/util/LifecycleBase") == 0 &&
                                   strcmp(ttm, "invalidTransition") == 0);
        if (!_expected_lifecycle &&
            (strstr(tto, "catalina") || strstr(tto, "tomcat") || strstr(tto, "coyote") ||
             strstr(tto, "FutureTask") || strstr(tto, "Feign") || strstr(tto, "feign") ||
             strstr(ten, "LifecycleException") || strstr(ten, "WebServerException") ||
             strstr(ten, "MultiThrowable") || strstr(ten, "FactoryBean") ||
             strstr(ten, "Feign")))
        {
            Value tmv = teo ? obj_field_value_any(vm, teo, "detailMessage") : v_null();
            const char *tms = (tmv.kind == VAL_REF) ? value_as_string(vm, &tmv) : NULL;
            fprintf(stderr, "[tomcat-exc] %s: %s at %s.%s pc=%u fc=%d\n",
                    ten, tms ? tms : "(null)", tto, ttm ? ttm : "?", throw_pc, vm->frame_count);
            Value tcv = teo ? obj_field_value_any(vm, teo, "cause") : v_null();
            for (int cdi = 0; cdi < 8 && tcv.kind == VAL_REF && tcv.data; cdi++)
            {
                Obj *tco = heap_get(vm, tcv.data);
                if (!tco)
                    break;
                const char *tcn = (tco->inst_class && tco->inst_class->name)
                                      ? tco->inst_class->name
                                      : "?";
                Value tcmv = obj_field_value_any(vm, tco, "detailMessage");
                const char *tcms = (tcmv.kind == VAL_REF) ? value_as_string(vm, &tcmv) : NULL;
                fprintf(stderr, "    caused-by %s: %s\n", tcn, tcms ? tcms : "(null)");
                tcv = obj_field_value_any(vm, tco, "cause");
            }
            for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 16; di--)
            {
                Frame *df = &vm->frames[di];
                const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
                const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
                fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
            }
            fflush(stderr);
        }
    }
    if (getenv("CSG_DEBUG_FATAL_EXC") && exc.kind == VAL_REF && vm->frame_count > 0)
    {
        Obj *feo = heap_get(vm, exc.data);
        const char *fen = (feo && feo->inst_class && feo->inst_class->name) ? feo->inst_class->name : "?";
        if (strstr(fen, "BeanCreationException") || strstr(fen, "BeanDefinitionStoreException") ||
            strstr(fen, "WebServerException") || strstr(fen, "LifecycleException") ||
            strstr(fen, "UnsatisfiedDependencyException") || strstr(fen, "BeanNotOfRequiredTypeException") ||
            strstr(fen, "ConversionNotSupportedException") || strstr(fen, "TypeMismatchException") ||
            strstr(fen, "ConversionFailedException") || strstr(fen, "NoClassDefFoundError") ||
            strstr(fen, "ExceptionInInitializerError") || strstr(fen, "NoSuchMethodError") ||
            strstr(fen, "AbstractMethodError") || strstr(fen, "StackOverflowError") ||
            strstr(fen, "OutOfMemoryError") || strstr(fen, "BeanInstantiationException"))
        {
            Value fmv = feo ? obj_field_value_any(vm, feo, "detailMessage") : v_null();
            const char *fms = (fmv.kind == VAL_REF) ? value_as_string(vm, &fmv) : NULL;
            fprintf(stderr, "[fatal-exc] %s: %s fc=%d pc=%u\n", fen, fms ? fms : "(null)", vm->frame_count, throw_pc);
            Value fcv = feo ? obj_field_value_any(vm, feo, "cause") : v_null();
            for (int fci = 0; fci < 6 && fcv.kind == VAL_REF && fcv.data; fci++)
            {
                Obj *fco = heap_get(vm, fcv.data);
                if (!fco)
                    break;
                const char *fcn = (fco->inst_class && fco->inst_class->name) ? fco->inst_class->name : "?";
                Value fcmv = obj_field_value_any(vm, fco, "detailMessage");
                const char *fcms = (fcmv.kind == VAL_REF) ? value_as_string(vm, &fcmv) : NULL;
                fprintf(stderr, "    cause %s: %s\n", fcn, fcms ? fcms : "(null)");
                fcv = obj_field_value_any(vm, fco, "cause");
            }
            for (int fdi = vm->frame_count - 1; fdi >= 0 && fdi >= vm->frame_count - 22; fdi--)
            {
                Frame *fdf = &vm->frames[fdi];
                const char *fdcn = (fdf->owner && fdf->owner->name) ? fdf->owner->name : "?";
                const char *fdmn = (fdf->method && fdf->clazz) ? cf_utf8(fdf->clazz, fdf->method->name_index) : "?";
                fprintf(stderr, "    #%s.%s pc=%u\n", fdcn, fdmn ? fdmn : "?", fdf->pc);
            }
            fflush(stderr);
        }
    }
    if ((vm->trace || getenv("CSG_TRACE_EXC")) && vm->frame_count > 0)
    {
        Frame *tf = &vm->frames[vm->frame_count - 1];
        const char *cn = (tf->owner && tf->owner->name) ? tf->owner->name : "?";
        const char *mn = (tf->method && tf->clazz)
                             ? cf_utf8(tf->clazz, tf->method->name_index)
                             : "?";
        const char *en = "?";
        if (exc.kind == VAL_REF)
        {
            Obj *eo = heap_get(vm, exc.data);
            if (eo && eo->inst_class && eo->inst_class->name)
                en = eo->inst_class->name;
        }
        fprintf(stderr, "  throw %s at %s.%s pc=%u\n", en, cn, mn ? mn : "?", throw_pc);
        for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 8; di--)
        {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz)
                                  ? cf_utf8(df->clazz, df->method->name_index)
                                  : "?";
            fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
        }
    }
    while (vm->frame_count > 0)
    {
        Frame *f = &vm->frames[vm->frame_count - 1];
        const MethodInfo *m = f->method;
        if (m && m->exceptions && m->exception_count > 0 && f->clazz)
        {
            for (uint16_t i = 0; i < m->exception_count; i++)
            {
                ExceptionEntry *e = &m->exceptions[i];
                if (pc < e->start_pc || pc >= e->end_pc)
                    continue;
                if (e->catch_type != 0)
                {
                    const char *catch_name = cp_class_utf8(f->clazz, e->catch_type);
                    if (!catch_name || !value_instanceof(vm, &exc, catch_name))
                        continue;
                }
                if (f->stack_cap < 1)
                {
                    fprintf(stderr, "csgv: max_stack=0 cannot deliver exception\n");
                    return -1;
                }
                if (getenv("CSG_DEBUG_REFRESH") && f->owner && f->owner->name &&
                    strstr(f->owner->name, "AbstractApplicationContext") && f->method)
                {
                    const char *_rfn = cf_utf8(f->clazz, f->method->name_index);
                    if (_rfn && strcmp(_rfn, "refresh") == 0)
                    {
                        Obj *_rex = exc.kind == VAL_REF ? heap_get(vm, exc.data) : NULL;
                        const char *_ren = (_rex && _rex->inst_class && _rex->inst_class->name)
                                               ? _rex->inst_class->name
                                               : "?";
                        Value _rmv = _rex ? obj_field_value_any(vm, _rex, "detailMessage") : v_null();
                        const char *_rms = (_rmv.kind == VAL_REF) ? value_as_string(vm, &_rmv) : NULL;
                        fprintf(stderr, "[refresh-catch] %s: %s handler_pc=%u throw_pc=%u fc=%d\n",
                                _ren, _rms ? _rms : "(null)", e->handler_pc, pc, vm->frame_count);
                        Value _rcv = _rex ? obj_field_value_any(vm, _rex, "cause") : v_null();
                        for (int _rci = 0; _rci < 10 && _rcv.kind == VAL_REF && _rcv.data; _rci++)
                        {
                            Obj *_rco = heap_get(vm, _rcv.data);
                            if (!_rco)
                                break;
                            const char *_rcn = (_rco->inst_class && _rco->inst_class->name)
                                                   ? _rco->inst_class->name
                                                   : "?";
                            Value _rcmv = obj_field_value_any(vm, _rco, "detailMessage");
                            const char *_rcms = (_rcmv.kind == VAL_REF) ? value_as_string(vm, &_rcmv) : NULL;
                            fprintf(stderr, "    refresh-cause %s: %s\n", _rcn, _rcms ? _rcms : "(null)");
                            _rcv = obj_field_value_any(vm, _rco, "cause");
                        }
                        for (int _rdi = vm->frame_count - 1; _rdi >= 0 && _rdi >= vm->frame_count - 24; _rdi--)
                        {
                            Frame *_rdf = &vm->frames[_rdi];
                            const char *_rdcn = (_rdf->owner && _rdf->owner->name) ? _rdf->owner->name : "?";
                            const char *_rdmn = (_rdf->method && _rdf->clazz)
                                                    ? cf_utf8(_rdf->clazz, _rdf->method->name_index)
                                                    : "?";
                            fprintf(stderr, "    #%s.%s pc=%u\n", _rdcn, _rdmn ? _rdmn : "?", _rdf->pc);
                        }
                        fflush(stderr);
                    }
                }
                f->sp = 0;
                f->stack[f->sp++] = exc;
                f->pc = e->handler_pc;
                if (getenv("CSG_DEBUG_DELIVER"))
                {
                    const char *_dm = (f->method && f->clazz) ? cf_utf8(f->clazz, f->method->name_index) : "?";
                    if (_dm && strstr(_dm, "instantiateWithFactoryMethod"))
                        fprintf(stderr, "[deliver] %s pc=%u->%u fc=%d idx=%d sp=%d\n",
                                _dm, pc, f->pc, vm->frame_count, (int)(f - vm->frames), f->sp);
                }
                exc_dispatch_note((int)(f - vm->frames));
                return 0;
            }
        }
        if (f->is_clinit)
        {
            vm->pending_clinit_exc = 1;
            vm->pending_exc = exc;
            frame_pop(vm, f);
            return 0;
        }
        if (vm->frame_count <= 1)
            break;
        pc = f->caller_at;
        frame_pop(vm, f);
    }
    const char *ename = "java/lang/Throwable";
    if (exc.kind == VAL_REF)
    {
        Obj *o = heap_get(vm, exc.data);
        if (o && o->inst_class && o->inst_class->name)
            ename = o->inst_class->name;
    }
    if (vm->trace)
    {
        for (int i = vm->frame_count - 1; i >= 0 && i >= vm->frame_count - 16; i--)
        {
            Frame *ff = &vm->frames[i];
            const char *cn = (ff->owner && ff->owner->name) ? ff->owner->name : "?";
            const char *mn = (ff->method && ff->clazz)
                                 ? cf_utf8(ff->clazz, ff->method->name_index)
                                 : "?";
            fprintf(stderr, "  at %s.%s pc=%u\n", cn, mn ? mn : "?", ff->pc);
        }
    }
    fprintf(stderr, "%s\n", ename);
    if (getenv("CSG_EXC") && exc.kind == VAL_REF)
    {
        Value cur = exc;
        for (int depth = 0; depth < 32 && cur.kind == VAL_REF; depth++)
        {
            Obj *eo = heap_get(vm, cur.data);
            if (!eo || !eo->inst_class)
                break;
            Value mv = obj_field_value_any(vm, eo, "detailMessage");
            const char *ms = (mv.kind == VAL_REF) ? value_as_string(vm, &mv) : NULL;
            fprintf(stderr, "[exc] %s: %s\n", eo->inst_class->name ? eo->inst_class->name : "?", ms ? ms : "(null)");
            Value cv = obj_field_value_any(vm, eo, "cause");
            if (cv.kind != VAL_REF || cv.data == cur.data)
                break;
            cur = cv;
        }
    }
    if (getenv("CSG_STACK"))
    {
        for (int i = vm->frame_count - 1; i >= 0 && i >= vm->frame_count - 24; i--)
        {
            Frame *ff = &vm->frames[i];
            const char *cn = (ff->owner && ff->owner->name) ? ff->owner->name : "?";
            const char *mn = (ff->method && ff->clazz)
                                 ? cf_utf8(ff->clazz, ff->method->name_index)
                                 : "?";
            fprintf(stderr, "  at %s.%s pc=%u\n", cn, mn ? mn : "?", ff->pc);
        }
    }
    return -1;
}

/* 方法调用/字段访问等字节码在 null 接收者上抛出的 JVM 异常。 */
int throw_null_pointer(Vm *vm, uint32_t at)
{
    return throw_exception_at(
        vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at);
}

/* 单线程可重入：仅维护持有计数，无等待队列 */
int monitor_enter_ref(Vm *vm, Value v, uint32_t at)
{
    if (v.kind == VAL_NULL)
    {
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at);
    }
    if (v.kind != VAL_REF)
    {
        fprintf(stderr, "csgv: monitorenter requires a reference\n");
        return -1;
    }
    Obj *o = heap_get(vm, v.data);
    if (!o)
    {
        Frame *cf_ = vm->frame_count > 0 ? &vm->frames[vm->frame_count - 1] : NULL;
        const char *cn_ = (cf_ && cf_->owner && cf_->owner->name) ? cf_->owner->name : "?";
        const char *mn_ = (cf_ && cf_->method && cf_->clazz) ? cf_utf8(cf_->clazz, cf_->method->name_index) : "?";
        fprintf(stderr, "csgv: monitorenter bad reference h=%d at %s.%s pc=%u frames=%d\n",
                (int)v.data, cn_, mn_ ? mn_ : "?", cf_ ? cf_->pc : 0, vm->frame_count);
        return -1;
    }
    o->monitor_count++;
    return 0;
}

int monitor_exit_ref(Vm *vm, Value v, uint32_t at)
{
    if (v.kind == VAL_NULL)
    {
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at);
    }
    if (v.kind != VAL_REF)
    {
        fprintf(stderr, "csgv: monitorexit requires a reference\n");
        return -1;
    }
    Obj *o = heap_get(vm, v.data);
    if (!o || o->monitor_count <= 0)
    {
        fprintf(stderr, "csgv: monitorexit: object not locked\n");
        return -1;
    }
    o->monitor_count--;
    (void)at;
    return 0;
}

int frame_enter_sync(Vm *vm, Frame *nf)
{
    nf->sync_handle = -1;
    nf->sync_class = NULL;
    if (!nf->method || !(nf->method->access_flags & ACC_SYNCHRONIZED))
        return 0;
    if (nf->method->access_flags & ACC_STATIC)
    {
        if (!nf->owner)
            return -1;
        nf->sync_class = nf->owner;
        nf->owner->monitor_count++;
        return 0;
    }
    if (nf->locals[0].kind != VAL_REF)
    {
        fprintf(stderr, "csgv: synchronized instance method without this\n");
        return -1;
    }
    nf->sync_handle = nf->locals[0].data;
    Obj *o = heap_get(vm, nf->sync_handle);
    if (!o)
        return -1;
    o->monitor_count++;
    return 0;
}

void frame_leave_sync(Vm *vm, Frame *f)
{
    if (!f)
        return;
    if (f->sync_class)
    {
        if (f->sync_class->monitor_count > 0)
            f->sync_class->monitor_count--;
        f->sync_class = NULL;
    }
    if (f->sync_handle >= 0)
    {
        Obj *o = heap_get(vm, f->sync_handle);
        if (o && o->monitor_count > 0)
            o->monitor_count--;
        f->sync_handle = -1;
    }
}

static inline int frame_slot_round(int n)
{
    if (n <= 0)
        return n;
    if (n <= 8)
        return 8;
    if (n <= 16)
        return 16;
    if (n <= 32)
        return 32;
    if (n <= 64)
        return 64;
    if (n <= 128)
        return 128;
    return n;
}

static void frame_depth_slots_free(FrameDepthSlots *fd)
{
    if (!fd)
        return;
    for (int d = 0; d < FRAME_CAP; d++)
    {
        free(fd[d].locals);
        free(fd[d].stack);
        fd[d].locals = NULL;
        fd[d].stack = NULL;
        fd[d].locals_cap = 0;
        fd[d].stack_cap = 0;
    }
}

static void frame_cache_free(Vm *vm)
{
    if (!vm)
        return;
    frame_depth_slots_free(vm->frame_depth_fallback);
    free(vm->frame_depth_fallback);
    vm->frame_depth_fallback = NULL;
    vm->frame_depth = NULL;
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next)
        frame_depth_slots_free(ts->frame_depth);
}

int binary_int(Vm *vm, Frame *f, uint8_t op, uint32_t at)
{
    if (f->sp < 2)
        return -1;
    Value bv = f->stack[--f->sp];
    Value av = f->stack[--f->sp];
    int32_t a, b;
    if (value_as_int(&av, &a) || value_as_int(&bv, &b))
        return -1;
    int32_t r = 0;
    switch (op)
    {
    case 0x60:
        r = a + b;
        break;
    case 0x64:
        r = a - b;
        break;
    case 0x68:
        r = a * b;
        break;
    case 0x6c:
        if (b == 0)
        {
            /* 抛出后不压结果：栈上只留 handler 需要的异常对象 */
            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0)
                return -1;
            return 0;
        }
        r = (a == INT32_MIN && b == -1) ? INT32_MIN : a / b;
        break;
    case 0x70:
        if (b == 0)
        {
            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0)
                return -1;
            return 0;
        }
        r = (a == INT32_MIN && b == -1) ? 0 : a % b;
        break;
    case 0x78: /* ishl */
        r = (int32_t)((uint32_t)a << (b & 0x1f));
        break;
    case 0x7a: /* ishr */
        r = a >> (b & 0x1f);
        break;
    case 0x7c: /* iushr */
        r = (int32_t)((uint32_t)a >> (b & 0x1f));
        break;
    case 0x7e: /* iand */
        r = a & b;
        break;
    case 0x80: /* ior */
        r = a | b;
        break;
    case 0x82: /* ixor */
        r = a ^ b;
        break;
    default:
        return -1;
    }
    f->stack[f->sp++] = v_int(r);
    return 0;
}

int find_field_index(const ClassFile *cf, const char *name)
{
    if (!cf || !name)
        return -1;
    double _pt0 = PROF_T0();
    int _fi = cf_find_field_index(cf, name);
    if (_pt0 > 0.0)
    {
        static int s_slot = -2;
        if (s_slot == -2)
            s_slot = prof_slot("find_field_index(indexed)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _fi;
}

int field_is_static(const ClassFile *cf, int field_index)
{
    if (!cf || field_index < 0 || (uint16_t)field_index >= cf->fields_count)
        return 0;
    return (cf->fields[field_index].access_flags & ACC_STATIC) != 0;
}

int static_slot_index(const ClassFile *cf, int field_index)
{
    if (!cf || field_index < 0)
        return -1;
    int slot = 0;
    for (uint16_t i = 0; (int)i < field_index; i++)
    {
        if (!(cf->fields[i].access_flags & ACC_STATIC))
            continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        slot += desc_slot_width(d);
    }
    return field_is_static(cf, field_index) ? slot : -1;
}

int instance_slot_index(const ClassFile *cf, int field_index)
{
    if (!cf || field_index < 0)
        return -1;
    if (field_is_static(cf, field_index))
        return -1;
    int slot = 0;
    for (uint16_t i = 0; (int)i < field_index; i++)
    {
        if (cf->fields[i].access_flags & ACC_STATIC)
            continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        slot += desc_slot_width(d);
    }
    return slot;
}

static int count_instance_slots(const ClassFile *cf)
{
    int n = 0;
    if (!cf)
        return 0;
    for (uint16_t i = 0; i < cf->fields_count; i++)
    {
        if (cf->fields[i].access_flags & ACC_STATIC)
            continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        n += desc_slot_width(d);
    }
    return n;
}

static int count_static_slots(const ClassFile *cf)
{
    int n = 0;
    if (!cf)
        return 0;
    for (uint16_t i = 0; i < cf->fields_count; i++)
    {
        if (!(cf->fields[i].access_flags & ACC_STATIC))
            continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        n += desc_slot_width(d);
    }
    return n;
}

/* ---------- 类层次：父类解析、字段布局、方法解析 ---------- */

/* 懒解析父类。NULL 表示没有父类（java/lang/Object）或父类不在 classpath 上。 */
LoadedClass *ensure_super(Vm *vm, LoadedClass *lc)
{
    if (!lc)
        return NULL;
    if (lc->super_linked)
        return lc->super;
    lc->super_linked = 1;
    if (!vm->loader)
        return NULL;
    if (lc->cf.super_class == 0 || lc->cf.super_class >= lc->cf.cp_count)
        return NULL;
    if (lc->cf.cp[lc->cf.super_class].tag != 7)
        return NULL;
    const char *name = cf_utf8(&lc->cf,
                               lc->cf.cp[lc->cf.super_class].u.class_ref.name_index);
    if (!name)
        return NULL;
    lc->super = cl_load(vm->loader, name);
    return lc->super;
}

/* 沿父类链查字段；成功时 owner 与 index 指向真正声明它的类 */
static int field_find_resolve(Vm *vm, LoadedClass *lc, const char *name,
                              LoadedClass **owner, int *index, int depth)
{
    if (!lc || depth > 32)
        return -1;
    int fi = find_field_index(&lc->cf, name);
    if (fi >= 0)
    {
        if (owner)
            *owner = lc;
        if (index)
            *index = fi;
        return 0;
    }
    /* JVMS 5.4.3.2：先递归查找直接父接口，再查找父类 */
    for (uint16_t i = 0; i < lc->cf.interfaces_count; i++)
    {
        LoadedClass *il = iface_at(vm, lc, i);
        if (!il)
            continue;
        if (field_find_resolve(vm, il, name, owner, index, depth + 1) == 0)
            return 0;
    }
    LoadedClass *sup = ensure_super(vm, lc);
    if (sup)
        return field_find_resolve(vm, sup, name, owner, index, depth + 1);
    return -1;
}

int field_find_chain(Vm *vm, LoadedClass *lc, const char *name,
                     LoadedClass **owner, int *index)
{
    if (lc && lc->link_state != 2 && lc->link_state != 3)
        class_link(vm, lc);
    return field_find_resolve(vm, lc, name, owner, index, 0);
}

/* 类层次判断：lc 是否为 target 或 target 的子类（供 Thread 子类等虚方法拦截用）。 */
int class_is_or_extends(Vm *vm, LoadedClass *lc, const char *target)
{
    for (int depth = 0; lc && depth < 64; depth++)
    {
        if (lc->name && strcmp(lc->name, target) == 0)
            return 1;
        lc = ensure_super(vm, lc);
    }
    return 0;
}

int instance_base(Vm *vm, LoadedClass *lc)
{
    if (!lc)
        return 0;
    if (lc->inst_base_ready)
        return lc->inst_base;
    if (lc->link_state != 2 && lc->link_state != 3)
        class_link(vm, lc);
    if (lc->inst_base_ready)
        return lc->inst_base;
    int total = 0;
    int guard = 0;
    LoadedClass *s = ensure_super(vm, lc);
    while (s && guard++ < 64)
    {
        total += count_instance_slots(&s->cf);
        s = ensure_super(vm, s);
    }
    lc->inst_base = total;
    lc->inst_base_ready = 1;
    return total;
}

int field_instance_slot(Vm *vm, LoadedClass *decl, int fi)
{
    if (!decl || fi < 0 || fi >= (int)decl->cf.fields_count)
        return -1;
    if (decl->link_state != 2 && decl->link_state != 3)
        class_link(vm, decl);
    if (decl->link_state == 2 && decl->inst_field_slot)
        return decl->inst_field_slot[fi];
    int rel = instance_slot_index(&decl->cf, fi);
    if (rel < 0)
        return -1;
    return instance_base(vm, decl) + rel;
}

int field_static_slot(LoadedClass *decl, int fi)
{
    if (!decl || fi < 0 || fi >= (int)decl->cf.fields_count)
        return -1;
    if (decl->link_state == 2 && decl->static_field_slot)
        return decl->static_field_slot[fi];
    return static_slot_index(&decl->cf, fi);
}

/* 把一个类自己声明的实例字段写进无标签槽模板（类型记录在 kinds） */
static int init_own_slots_buf(Vm *vm, uint64_t *slots, uint8_t *kinds,
                              int slot_count, LoadedClass *lc)
{
    int base = instance_base(vm, lc);
    const ClassFile *cf = &lc->cf;
    for (uint16_t fi = 0; fi < cf->fields_count; fi++)
    {
        if (cf->fields[fi].access_flags & ACC_STATIC)
            continue;
        int si = (lc->link_state == 2 && lc->inst_field_slot)
                     ? lc->inst_field_slot[fi]
                     : base + instance_slot_index(cf, (int)fi);
        if (si < 0 || si >= slot_count)
            return -1;
        const char *desc = cf_utf8(cf, cf->fields[fi].desc_index);
        kinds[si] = VAL_INT;
        slots[si] = 0;
        if (desc && desc[0] == 'J')
        {
            kinds[si] = VAL_LONG;
            if (si + 1 < slot_count)
                kinds[si + 1] = VAL_TOP;
        }
        else if (desc && desc[0] == 'D')
        {
            kinds[si] = VAL_DOUBLE;
            if (si + 1 < slot_count)
                kinds[si + 1] = VAL_TOP;
        }
        else if (desc && desc[0] == 'F')
        {
            kinds[si] = VAL_FLOAT;
        }
        else if (desc && (desc[0] == 'L' || desc[0] == '['))
        {
            kinds[si] = VAL_REF; /* sentinel = null */
            slots[si] = (uint64_t)INST_SLOT_NULL_REF;
        }
    }
    return 0;
}

int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc)
{
    if (lc->link_state != 2 && lc->link_state != 3)
        class_link(vm, lc);
    if (!lc->inst_slot_ready)
    {
        int n = lc->link_state == 2 ? lc->inst_total_slots
                                    : instance_base(vm, lc) + count_instance_slots(&lc->cf);
        uint64_t *proto = NULL;
        uint8_t *kinds = NULL;
        if (n > 0)
        {
            proto = calloc((size_t)n, sizeof(uint64_t));
            kinds = (uint8_t *)calloc((size_t)n, sizeof(uint8_t));
            if (!proto || !kinds)
            {
                free(proto);
                free(kinds);
                return -1;
            }
            /* 父类槽位按各自声明初始化：引用类型槽值 0 即 null */
            int guard = 0;
            LoadedClass *s = ensure_super(vm, lc);
            while (s && guard++ < 64)
            {
                if (init_own_slots_buf(vm, proto, kinds, n, s) != 0)
                {
                    free(proto);
                    free(kinds);
                    return -1;
                }
                s = ensure_super(vm, s);
            }
            if (init_own_slots_buf(vm, proto, kinds, n, lc) != 0)
            {
                free(proto);
                free(kinds);
                return -1;
            }
        }
        lc->inst_slot_count = n;
        lc->inst_slot_proto = proto;
        lc->inst_slot_kinds = kinds;
        lc->inst_slot_ready = 1;
    }
    int n = lc->inst_slot_count;
    o->slot_count = n;
    if (n <= 0)
    {
        o->slots = NULL;
        return 0;
    }
    /* 小对象槽位内嵌在 Obj 尾部，与对象头同一次分配；大对象仍走 arena。 */
    if (n <= 4)
    {
        o->slots = o->inline_slots;
    }
    else
    {
        o->slots = (uint64_t *)vm_arena_alloc(vm, (size_t)n * sizeof(uint64_t));
        if (!o->slots)
            return -1;
    }
    memcpy(o->slots, lc->inst_slot_proto, (size_t)n * sizeof(uint64_t));
    return 0;
}

/* 接口列表里的第 i 项解析成 LoadedClass（cf.interfaces[i] 是 Class 下标） */
static LoadedClass *iface_at(Vm *vm, LoadedClass *lc, int i)
{
    if (!vm->loader || !lc)
        return NULL;
    if (i < 0 || (uint16_t)i >= lc->cf.interfaces_count)
        return NULL;

    uint16_t count = lc->cf.interfaces_count;
    if (!lc->iface_cache)
    {
        lc->iface_cache = calloc(count ? count : 1, sizeof(*lc->iface_cache));
        if (!lc->iface_cache)
            return NULL;
    }

    LoadedClass *cached = lc->iface_cache[i];
    if (cached)
        return cached;

    uint16_t ci = lc->cf.interfaces[i];
    if (ci == 0 || ci >= lc->cf.cp_count || lc->cf.cp[ci].tag != 7)
        return NULL;
    const char *name = cf_utf8(&lc->cf, lc->cf.cp[ci].u.class_ref.name_index);
    if (!name)
        return NULL;

    /* 解析失败不写缓存：保持历史行为，允许后续类路径/初始化状态变化后重试。 */
    LoadedClass *resolved = cl_load(vm->loader, name);
    if (resolved)
        lc->iface_cache[i] = resolved;
    return resolved;
}

/* 在 lc 的直接父接口（递归下去）里找方法。
   prefer_concrete=1 时跳过 abstract 声明——用于「挑默认实现」；
   为 0 时按解析语义返回第一个声明，abstract 也算解析到了。 */
static LoadedClass *iface_find(Vm *vm, LoadedClass *lc, const char *name,
                               const char *desc, int prefer_concrete,
                               const MethodInfo **out, int depth)
{
    if (!lc || depth > 32)
        return NULL;
    for (int i = 0; i < (int)lc->cf.interfaces_count; i++)
    {
        LoadedClass *iface = iface_at(vm, lc, i);
        if (!iface)
            continue;
        const MethodInfo *m = cf_find_method(&iface->cf, name, desc);
        if (m && (!prefer_concrete || !(m->access_flags & ACC_ABSTRACT)))
        {
            if (out)
                *out = m;
            return iface;
        }
        LoadedClass *r = iface_find(vm, iface, name, desc, prefer_concrete, out,
                                    depth + 1);
        if (r)
            return r;
    }
    return NULL;
}

/* 类的整条父链上所有直接接口的并集（JVMS 5.4.3.3 第 3 步） */
static LoadedClass *iface_find_all(Vm *vm, LoadedClass *lc, const char *name,
                                   const char *desc, int prefer_concrete,
                                   const MethodInfo **out)
{
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = ensure_super(vm, c))
    {
        LoadedClass *r = iface_find(vm, c, name, desc, prefer_concrete, out, 0);
        if (r)
            return r;
    }
    return NULL;
}

/* 接口方法解析（JVMS 5.4.3.4）：接口自身 → 父接口 → Object 的公有实例方法。 */
LoadedClass *iface_resolve(Vm *vm, LoadedClass *iface, const char *name,
                           const char *desc, const MethodInfo **out)
{
    const MethodInfo *m = cf_find_method(&iface->cf, name, desc);
    if (m)
    {
        if (out)
            *out = m;
        return iface;
    }
    LoadedClass *decl = iface_find(vm, iface, name, desc, 0, out, 0);
    if (decl)
        return decl;
    /* JVMS 5.4.3.4 第 3 步：Object 的 public 实例方法可作为接口符号引用的解析结果。 */
    if (vm && vm->loader)
    {
        LoadedClass *obj = cl_load(vm->loader, "java/lang/Object");
        if (obj)
        {
            const MethodInfo *om = cf_find_method(&obj->cf, name, desc);
            if (om && (om->access_flags & ACC_PUBLIC) &&
                !(om->access_flags & ACC_STATIC))
            {
                if (out)
                    *out = om;
                return obj;
            }
        }
    }
    return NULL;
}

/* 沿父类链查方法（JVMS 5.4.3.3 的方法解析顺序）：类链优先，再接口。
   抽象方法也视为「解析成功」——能不能调用由选择阶段判断。 */
LoadedClass *method_owner_uncached(Vm *vm, LoadedClass *lc,
                                   const char *name, const char *desc,
                                   const MethodInfo **out)
{
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = ensure_super(vm, c))
    {
        const MethodInfo *m = cf_find_method(&c->cf, name, desc);
        if (m)
        {
            if (out)
                *out = m;
            return c;
        }
    }
    return iface_find_all(vm, lc, name, desc, 0, out);
}

/* 符号方法解析的跨调用点缓存。每个常量池调用点自身已有 CpMethodRes，但不同
   类中大量重复的 JDK/Spring 符号引用仍会重复走父链和接口查找。类层次在类
   加载后固定，因此 (点名类, name, desc) 的成功解析结果可全局共享。 */
#define METHOD_LINK_CACHE_SHIFT 14
#define METHOD_LINK_CACHE_SIZE (1u << METHOD_LINK_CACHE_SHIFT)
struct MethodLinkEntry
{
    LoadedClass *owner;
    LoadedClass *decl;
    const MethodInfo *m;
    const char *name;
    const char *desc;
    uint32_t hash;
};
static struct MethodLinkEntry g_method_link_cache[METHOD_LINK_CACHE_SIZE];

static uint32_t method_link_hash(const LoadedClass *owner, const char *name,
                                 const char *desc)
{
    uint32_t h = (uint32_t)((uintptr_t)owner >> 4) * 2654435761u;
    if (name)
    {
        while (*name)
        {
            h ^= (unsigned char)*name++;
            h *= 16777619u;
        }
    }
    h ^= 0x85ebca6bu;
    if (desc)
    {
        while (*desc)
        {
            h ^= (unsigned char)*desc++;
            h *= 16777619u;
        }
    }
    return h;
}

LoadedClass *method_owner_cached(Vm *vm, LoadedClass *lc,
                                 const char *name, const char *desc,
                                 const MethodInfo **out)
{
    if (!lc || !name || !desc)
    {
        return method_owner_uncached(vm, lc, name, desc, out);
    }

    uint32_t h = method_link_hash(lc, name, desc);
    struct MethodLinkEntry *e =
        &g_method_link_cache[h & (METHOD_LINK_CACHE_SIZE - 1)];
    if (e->hash == h && e->owner == lc && e->decl && e->m && e->name &&
        e->desc && strcmp(e->name, name) == 0 &&
        strcmp(e->desc, desc) == 0)
    {
        if (out)
            *out = e->m;
        return e->decl;
    }

    double _pt0 = PROF_T0();
    LoadedClass *decl = method_owner_uncached(vm, lc, name, desc, out);
    if (_pt0 > 0.0)
    {
        static int s_slot = -2;
        if (s_slot == -2)
            s_slot = prof_slot("method_owner(resolve)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }

    if (decl && out && *out)
    {
        e->hash = h;
        e->owner = lc;
        e->decl = decl;
        e->m = *out;
        e->name = name;
        e->desc = desc;
    }
    return decl;
}

/* 一个「接口方法声明」候选 */
typedef struct
{
    LoadedClass *iface;
    const MethodInfo *m;
} IfaceMethod;

int iface_implements(Vm *vm, LoadedClass *lc, LoadedClass *sup, int depth);

/* 收集 lc 的整条父链上所有（传递）父接口里 name/desc 匹配的**非抽象**方法。
   菱形继承会让同一个接口被走到两次，所以按接口去重。 */
static void collect_defaults(Vm *vm, LoadedClass *lc, const char *name,
                             const char *desc, IfaceMethod *out, int *count,
                             int cap, int depth)
{
    if (!lc || depth > 32)
        return;
    for (int i = 0; i < (int)lc->cf.interfaces_count; i++)
    {
        LoadedClass *iface = iface_at(vm, lc, i);
        if (!iface)
            continue;
        int dup = 0;
        for (int k = 0; k < *count; k++)
        {
            if (out[k].iface == iface)
            {
                dup = 1;
                break;
            }
        }
        if (!dup && *count < cap)
        {
            const MethodInfo *m = cf_find_method(&iface->cf, name, desc);
            if (m && !(m->access_flags & ACC_ABSTRACT) &&
                !(m->access_flags & ACC_STATIC))
            {
                out[*count].iface = iface;
                out[*count].m = m;
                (*count)++;
            }
        }
        collect_defaults(vm, iface, name, desc, out, count, cap, depth + 1);
    }
}

/* 接口默认方法的选择（JVMS 5.4.3.3 / 6.5 invokeinterface）：
   在接收者类的整个接口闭包里找默认实现，只保留「极大特化」的那些——
   声明它的接口不被另一个同样声明它的接口特化。正好剩下一个才算选中。
   这对应真实 JVM 的 itable：接口表里更具体的实现覆盖更一般的。
   返回 1=唯一命中，0=没有默认实现，-1=多个互不相关的默认实现。 */
static int iface_pick_default(Vm *vm, LoadedClass *cls, const char *name,
                              const char *desc, LoadedClass **owner_out,
                              const MethodInfo **out, int report)
{
    IfaceMethod cands[64];
    int n = 0;
    int guard = 0;
    for (LoadedClass *c = cls; c && guard++ < 64; c = ensure_super(vm, c))
    {
        collect_defaults(vm, c, name, desc, cands, &n, 64, 0);
    }
    int best = -1;
    int best_count = 0;
    for (int i = 0; i < n; i++)
    {
        int shadowed = 0;
        for (int j = 0; j < n && !shadowed; j++)
        {
            if (i == j || cands[i].iface == cands[j].iface)
                continue;
            if (iface_implements(vm, cands[j].iface, cands[i].iface, 0))
            {
                shadowed = 1;
            }
        }
        if (shadowed)
            continue;
        best = i;
        best_count++;
    }
    if (best_count == 1)
    {
        if (owner_out)
            *owner_out = cands[best].iface;
        if (out)
            *out = cands[best].m;
        return 1;
    }
    if (best_count == 0)
        return 0;
    if (report)
        fprintf(stderr, "csgv: %d unrelated default methods named %s\n", best_count,
                name ? name : "?");
    return -1;
}

/* ===== 类链接期一次性构建：固定字段槽位 + vtable / itable ===== */

static uint32_t dispatch_hash(const char *name, const char *desc)
{
    uint32_t h = 2166136261u;
    if (name)
    {
        while (*name)
        {
            h ^= (unsigned char)*name++;
            h *= 16777619u;
        }
    }
    h ^= 0xffu;
    h *= 16777619u;
    if (desc)
    {
        while (*desc)
        {
            h ^= (unsigned char)*desc++;
            h *= 16777619u;
        }
    }
    return h ? h : 1u;
}

static int dispatch_slot_eq(const VmDispatchSlot *s, const char *name,
                            const char *desc, uint32_t hash)
{
    if (!s || s->hash != hash || !s->name || !s->desc)
        return 0;
    if (s->name != name && strcmp(s->name, name) != 0)
        return 0;
    if (s->desc != desc && strcmp(s->desc, desc) != 0)
        return 0;
    return 1;
}

/* 在已链接类的 vtable+itable 中查找方法：一次哈希探测，不再沿父链/接口闭包 strcmp。 */
static VmDispatchSlot *class_dispatch_find(const LoadedClass *lc, const char *name,
                                           const char *desc, uint32_t *hash_out)
{
    if (!lc || lc->link_state != 2 || !lc->method_index || !lc->dispatch ||
        !name || !desc || lc->method_index_cap <= 0)
        return NULL;
    uint32_t h = dispatch_hash(name, desc);
    if (hash_out)
        *hash_out = h;
    uint32_t mask = (uint32_t)lc->method_index_cap - 1u;
    for (uint32_t probe = 0; probe < (uint32_t)lc->method_index_cap; probe++)
    {
        int32_t v = lc->method_index[(h + probe) & mask];
        if (!v)
            return NULL;
        VmDispatchSlot *s = &lc->dispatch[v - 1];
        if (dispatch_slot_eq(s, name, desc, h))
            return s;
    }
    return NULL;
}

typedef struct
{
    const char *name;
    const char *desc;
} LinkIfaceMethod;

static int link_iface_method_push(LinkIfaceMethod **arr, int *n, int *cap,
                                  const char *name, const char *desc)
{
    for (int i = 0; i < *n; i++)
    {
        if ((*arr)[i].name == name || strcmp((*arr)[i].name, name) == 0)
        {
            if ((*arr)[i].desc == desc || strcmp((*arr)[i].desc, desc) == 0)
                return 0;
        }
    }
    if (*n >= *cap)
    {
        int nc = *cap ? *cap * 2 : 32;
        LinkIfaceMethod *tmp = realloc(*arr, (size_t)nc * sizeof(*tmp));
        if (!tmp)
            return -1;
        *arr = tmp;
        *cap = nc;
    }
    (*arr)[*n].name = name;
    (*arr)[*n].desc = desc;
    (*n)++;
    return 0;
}

static int link_collect_iface_methods(Vm *vm, LoadedClass *iface,
                                      LinkIfaceMethod **arr, int *n, int *cap,
                                      int depth)
{
    if (!iface || depth > 32)
        return 0;
    for (uint16_t i = 0; i < iface->cf.methods_count; i++)
    {
        MethodInfo *m = &iface->cf.methods[i];
        if (m->access_flags & (ACC_STATIC | ACC_PRIVATE))
            continue;
        const char *name = cf_utf8(&iface->cf, m->name_index);
        const char *desc = cf_utf8(&iface->cf, m->desc_index);
        if (!name || !name[0] || name[0] == '<' || !desc)
            continue;
        if (link_iface_method_push(arr, n, cap, name, desc) != 0)
            return -1;
    }
    for (uint16_t i = 0; i < iface->cf.interfaces_count; i++)
    {
        LoadedClass *sup = iface_at(vm, iface, i);
        if (sup && link_collect_iface_methods(vm, sup, arr, n, cap, depth + 1) != 0)
            return -1;
    }
    return 0;
}

static int link_build_method_index(LoadedClass *lc, int count)
{
    if (count <= 0)
        return 0;
    int cap = 16;
    while (cap < count * 2)
        cap <<= 1;
    int32_t *idx = calloc((size_t)cap, sizeof(*idx));
    if (!idx)
        return -1;
    uint32_t mask = (uint32_t)cap - 1u;
    for (int i = 0; i < count; i++)
    {
        VmDispatchSlot *s = &lc->dispatch[i];
        uint32_t h = s->hash ? s->hash : dispatch_hash(s->name, s->desc);
        s->hash = h;
        uint32_t p = h & mask;
        while (idx[p])
            p = (p + 1u) & mask;
        idx[p] = i + 1;
    }
    lc->method_index = idx;
    lc->method_index_cap = cap;
    return 0;
}

static int class_link_slow(Vm *vm, LoadedClass *lc)
{
    LoadedClass *sup = ensure_super(vm, lc);
    int sup_vcount = 0;
    if (sup)
    {
        if (class_link(vm, sup) != 0)
            return -1;
        sup_vcount = sup->vtable_count;
    }

    /* 固定字段槽位：父类槽位前缀 + 本类声明顺序，链接后不再改变。 */
    int base = sup ? sup->inst_total_slots : 0;
    int inst_n = count_instance_slots(&lc->cf);
    int32_t *inst_slots = lc->cf.fields_count
                              ? malloc((size_t)lc->cf.fields_count * sizeof(*inst_slots))
                              : NULL;
    int32_t *stat_slots = lc->cf.fields_count
                              ? malloc((size_t)lc->cf.fields_count * sizeof(*stat_slots))
                              : NULL;
    if (lc->cf.fields_count && (!inst_slots || !stat_slots))
    {
        free(inst_slots);
        free(stat_slots);
        return -1;
    }
    int inst_cur = 0, stat_cur = 0;
    for (uint16_t i = 0; i < lc->cf.fields_count; i++)
    {
        inst_slots[i] = -1;
        stat_slots[i] = -1;
        const char *d = cf_utf8(&lc->cf, lc->cf.fields[i].desc_index);
        int w = desc_slot_width(d);
        if (lc->cf.fields[i].access_flags & ACC_STATIC)
        {
            stat_slots[i] = stat_cur;
            stat_cur += w;
        }
        else
        {
            inst_slots[i] = base + inst_cur;
            inst_cur += w;
        }
    }
    lc->inst_field_slot = inst_slots;
    lc->static_field_slot = stat_slots;
    lc->inst_base = base;
    lc->inst_base_ready = 1;
    lc->inst_total_slots = base + inst_n;

    /* 接口闭包里出现过的全部实例方法签名（用于生成 itable 默认实现）。 */
    LinkIfaceMethod *ims = NULL;
    int im_n = 0, im_cap = 0;
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = ensure_super(vm, c))
    {
        for (uint16_t i = 0; i < c->cf.interfaces_count; i++)
        {
            LoadedClass *iface = iface_at(vm, c, i);
            if (!iface)
                continue;
            if (link_collect_iface_methods(vm, iface, &ims, &im_n, &im_cap, 0) != 0)
            {
                free(ims);
                return -1;
            }
        }
    }

    int cap = sup_vcount + (int)lc->cf.methods_count + im_n;
    VmDispatchSlot *disp = cap > 0 ? calloc((size_t)cap, sizeof(*disp)) : NULL;
    if (cap > 0 && !disp)
    {
        free(ims);
        return -1;
    }
    int vcount = 0;
    if (sup && sup_vcount > 0)
    {
        memcpy(disp, sup->dispatch, (size_t)sup_vcount * sizeof(*disp));
        vcount = sup_vcount;
    }
    for (uint16_t i = 0; i < lc->cf.methods_count; i++)
    {
        const MethodInfo *m = &lc->cf.methods[i];
        if (m->access_flags & ACC_STATIC)
            continue;
        const char *name = cf_utf8(&lc->cf, m->name_index);
        const char *desc = cf_utf8(&lc->cf, m->desc_index);
        if (!name || !name[0] || name[0] == '<' || !desc)
            continue;
        int found = -1;
        for (int k = 0; k < vcount; k++)
        {
            if ((disp[k].name == name || strcmp(disp[k].name, name) == 0) &&
                (disp[k].desc == desc || strcmp(disp[k].desc, desc) == 0))
            {
                found = k;
                break;
            }
        }
        if (found >= 0)
        {
            disp[found].decl = lc;
            disp[found].m = m;
            disp[found].hash = 0;
        }
        else
        {
            disp[vcount].name = name;
            disp[vcount].desc = desc;
            disp[vcount].decl = lc;
            disp[vcount].m = m;
            disp[vcount].hash = 0;
            vcount++;
        }
    }
    int icount = 0;
    for (int i = 0; i < im_n; i++)
    {
        const char *name = ims[i].name, *desc = ims[i].desc;
        int found = -1;
        for (int k = 0; k < vcount; k++)
        {
            if ((disp[k].name == name || strcmp(disp[k].name, name) == 0) &&
                (disp[k].desc == desc || strcmp(disp[k].desc, desc) == 0))
            {
                found = k;
                break;
            }
        }
        if (found >= 0)
            continue; /* 类/父类实现优先于接口默认方法 */
        LoadedClass *idecl = NULL;
        const MethodInfo *im = NULL;
        if (iface_pick_default(vm, lc, name, desc, &idecl, &im, 0) != 1 || !im ||
            !idecl)
            continue;
        VmDispatchSlot *s = &disp[vcount + icount];
        s->name = name;
        s->desc = desc;
        s->decl = idecl;
        s->m = im;
        s->hash = 0;
        icount++;
    }
    free(ims);

    int total = vcount + icount;
    if (total <= 0)
    {
        free(disp);
        disp = NULL;
    }
    lc->dispatch = disp;
    lc->vtable_count = vcount;
    lc->itable_count = icount;
    lc->dispatch_count = total;
    if (total > 0 && link_build_method_index(lc, total) != 0)
        return -1;
    return 0;
}

/* 类链接入口：只在首次需要方法选择/字段槽位时执行一次；失败则回退旧解析路径。 */
int class_link(Vm *vm, LoadedClass *lc)
{
    if (!lc)
        return -1;
    if (lc->link_state == 2)
        return 0;
    if (lc->link_state == 3)
        return -1;
    if (lc->link_state == 1)
        return -1; /* 继承环或重入：本次放弃，调用方走旧路径 */
    lc->link_state = 1;
    int rc = class_link_slow(vm, lc);
    if (rc == 0)
    {
        lc->link_state = 2;
        return 0;
    }
    lc->link_state = 3;
    free(lc->inst_field_slot);
    lc->inst_field_slot = NULL;
    free(lc->static_field_slot);
    lc->static_field_slot = NULL;
    free(lc->dispatch);
    lc->dispatch = NULL;
    free(lc->method_index);
    lc->method_index = NULL;
    lc->vtable_count = lc->itable_count = lc->dispatch_count = lc->method_index_cap = 0;
    return -1;
}

/* 运行期方法选择（JVMS 5.4.6）：从接收者的实际类出发，
   先找类层次里最具体的声明（抽象声明也会被选中，随后报 AbstractMethodError），
   类里都没有才去找接口的默认方法。这等价于 vtable 命中后再查 itable。 */
int select_impl(Vm *vm, LoadedClass *cls, const char *name,
                const char *desc, LoadedClass **owner_out,
                const MethodInfo **out)
{
    if (!cls || !name || !desc)
        return 0;
    if (cls->link_state != 2 && cls->link_state != 3)
        class_link(vm, cls);
    if (cls->link_state == 2)
    {
        VmDispatchSlot *s = class_dispatch_find(cls, name, desc, NULL);
        if (s && s->m)
        {
            if (owner_out)
                *owner_out = s->decl;
            if (out)
                *out = s->m;
            return 1;
        }
        /* 链接表只收录类/父类实现与唯一默认方法；未命中时交给旧路径处理
           抽象方法/默认方法冲突等诊断，保证报错语义不变。 */
        return iface_pick_default(vm, cls, name, desc, owner_out, out, 1);
    }
    int guard = 0;
    for (LoadedClass *c = cls; c && guard++ < 64; c = ensure_super(vm, c))
    {
        const MethodInfo *m = cf_find_method(&c->cf, name, desc);
        if (m)
        {
            if (owner_out)
                *owner_out = c;
            if (out)
                *out = m;
            return 1;
        }
    }
    return iface_pick_default(vm, cls, name, desc, owner_out, out, 1);
}

/* 多态方法选择的全局直接映射缓存。
   单调用点 IC 只保留一个 receiver；Spring/Tomcat 中常见 bimorphic/megamorphic
   调用点会在少数实际类之间反复切换。类加载后类层次和 MethodInfo 地址固定，
   因此 (实际接收者类, name, desc) 的成功选择结果可跨调用点复用。
   只缓存唯一/成功选中的结果；默认方法冲突或暂时解析失败仍每次重走原逻辑。 */
#define METHOD_SEL_CACHE_SHIFT 14
#define METHOD_SEL_CACHE_SIZE (1u << METHOD_SEL_CACHE_SHIFT)
struct MethodSelEntry
{
    LoadedClass *recv;
    LoadedClass *decl;
    const MethodInfo *m;
    const char *name;
    const char *desc;
    uint32_t hash;
};
static struct MethodSelEntry g_method_sel_cache[METHOD_SEL_CACHE_SIZE];

static uint32_t method_sel_hash(const LoadedClass *cls, const char *name,
                                const char *desc)
{
    uint32_t h = (uint32_t)((uintptr_t)cls >> 4) * 2654435761u;
    if (name)
    {
        while (*name)
        {
            h ^= (unsigned char)*name++;
            h *= 16777619u;
        }
    }
    h ^= 0x9e3779b9u;
    if (desc)
    {
        while (*desc)
        {
            h ^= (unsigned char)*desc++;
            h *= 16777619u;
        }
    }
    return h;
}

int select_impl_cached(Vm *vm, LoadedClass *cls, const char *name,
                       const char *desc, LoadedClass **owner_out,
                       const MethodInfo **out)
{
    if (!cls || !name || !desc)
    {
        return select_impl(vm, cls, name, desc, owner_out, out);
    }

    uint32_t h = method_sel_hash(cls, name, desc);
    struct MethodSelEntry *e =
        &g_method_sel_cache[h & (METHOD_SEL_CACHE_SIZE - 1)];
    if (e->hash == h && e->recv == cls && e->m && e->name && e->desc &&
        strcmp(e->name, name) == 0 && strcmp(e->desc, desc) == 0)
    {
        if (owner_out)
            *owner_out = e->decl;
        if (out)
            *out = e->m;
        return 1;
    }

    double _pt0 = PROF_T0();
    int rc = select_impl(vm, cls, name, desc, owner_out, out);
    if (_pt0 > 0.0)
    {
        static int s_slot = -2;
        if (s_slot == -2)
            s_slot = prof_slot("select_impl(resolve)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }

    if (rc == 1 && out && *out && owner_out && *owner_out)
    {
        e->hash = h;
        e->recv = cls;
        e->decl = *owner_out;
        e->m = *out;
        /* 字符串来自接收者/调用点常量池，类卸载前有效；这里只做内容比较，
           不依赖两个 ClassFile 中 UTF8 指针相同。 */
        e->name = name;
        e->desc = desc;
    }
    return rc;
}

/* lc 或它的任一（传递）父接口是不是 sup */
int iface_implements(Vm *vm, LoadedClass *lc, LoadedClass *sup, int depth)
{
    if (!lc || depth > 32)
        return 0;
    for (int i = 0; i < (int)lc->cf.interfaces_count; i++)
    {
        LoadedClass *iface = iface_at(vm, lc, i);
        if (!iface)
            continue;
        if (iface == sup)
            return 1;
        if (iface_implements(vm, iface, sup, depth + 1))
            return 1;
    }
    LoadedClass *s = ensure_super(vm, lc);
    return s ? iface_implements(vm, s, sup, depth + 1) : 0;
}

/* (实际类, 目标类) 子类型判定结果的小容量冷路径缓存。
   checkcast/instanceof 热路径已有调用点 IC；这里只兜底 IC miss、反射/异常匹配等
   低频路径。16K 直映数组约 384KB 会挤占 L2/L3 且被多线程共享写入，现降级为
   512 项（12KB）直接映射缓存，仍保留跨调用点复用，后续按 profile 再决定去留。 */
#define SUBTYPE_CACHE_SIZE 512u
typedef struct
{
    LoadedClass *sub;
    LoadedClass *sup;
    uint8_t res;
} SubtypeCacheEnt;
static SubtypeCacheEnt g_subtype_cache[SUBTYPE_CACHE_SIZE];

static inline uint32_t subtype_cache_slot(const LoadedClass *sub, const LoadedClass *sup)
{
    uint64_t a = (uint64_t)(uintptr_t)sub;
    uint64_t b = (uint64_t)(uintptr_t)sup;
    uint64_t h = (a >> 4) * 0x9e3779b97f4a7c15ULL ^ (b >> 4) * 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 29;
    return (uint32_t)(h & (SUBTYPE_CACHE_SIZE - 1u));
}

/* sub 是否是 sup 的同类、子类，或实现了 sup 这个接口。
   cl_load 按类名缓存，所以指针比较是可靠的。 */
int class_is_subtype(Vm *vm, LoadedClass *sub, LoadedClass *sup)
{
    if (sub && sup && sup->is_object_class)
        return 1;
    if (!sub || !sup)
        return 0;
    if (sub == sup)
        return 1;
    uint32_t slot = subtype_cache_slot(sub, sup);
    SubtypeCacheEnt *ce = &g_subtype_cache[slot];
    if (ce->sub == sub && ce->sup == sup)
        return (int)ce->res;
    int res = 0;
    int guard = 0;
    for (LoadedClass *c = sub; c && guard++ < 64; c = ensure_super(vm, c))
    {
        if (c == sup)
        {
            res = 1;
            break;
        }
    }
    if (!res)
        res = iface_implements(vm, sub, sup, 0);
    ce->sub = sub;
    ce->sup = sup;
    ce->res = (uint8_t)(res ? 1 : 0);
    return res;
}

/* 数组对象 → JVM 二进制名；buf 仅拼描述符时使用 */
const char *obj_array_binary_name(const Obj *o, char *buf, size_t cap)
{
    if (!o)
        return NULL;
    switch (o->kind)
    {
    case OBJ_INT_ARRAY:
        return "[I";
    case OBJ_LONG_ARRAY:
        return "[J";
    case OBJ_FLOAT_ARRAY:
        return "[F";
    case OBJ_DOUBLE_ARRAY:
        return "[D";
    case OBJ_BYTE_ARRAY:
        return "[B";
    case OBJ_CHAR_ARRAY:
        return "[C";
    case OBJ_SHORT_ARRAY:
        return "[S";
    case OBJ_STRING_ARRAY:
        return "[Ljava/lang/String;";
    case OBJ_REF_ARRAY:
    {
        if (o->elem_cls)
        {
            if (!buf || cap < 8)
                return NULL;
            /* elem_cls 以 '[' 开头：存的是完整组件二进制名（三维外层等） */
            if (o->elem_cls[0] == '[')
            {
                snprintf(buf, cap, "[%s", o->elem_cls);
                return buf;
            }
            if (o->elem_kind == OBJ_REF_ARRAY)
                snprintf(buf, cap, "[[L%s;", o->elem_cls);
            else
                snprintf(buf, cap, "[L%s;", o->elem_cls);
            return buf;
        }
        const char *inner = NULL;
        switch (o->elem_kind)
        {
        case OBJ_INT_ARRAY:
            inner = "[I";
            break;
        case OBJ_LONG_ARRAY:
            inner = "[J";
            break;
        case OBJ_FLOAT_ARRAY:
            inner = "[F";
            break;
        case OBJ_DOUBLE_ARRAY:
            inner = "[D";
            break;
        case OBJ_BYTE_ARRAY:
            inner = "[B";
            break;
        case OBJ_CHAR_ARRAY:
            inner = "[C";
            break;
        case OBJ_SHORT_ARRAY:
            inner = "[S";
            break;
        case OBJ_STRING_ARRAY:
            inner = "[Ljava/lang/String;";
            break;
        default:
            return NULL;
        }
        if (!buf || cap < 3)
            return NULL;
        snprintf(buf, cap, "[%s", inner);
        return buf;
    }
    default:
        return NULL;
    }
}

/* 引用数组协变：组件 S <: T ⇒ [LS; <: [LT;；二维递归 */
static int array_binary_is_subtype(Vm *vm, const char *sub, const char *sup)
{
    if (!sub || !sup)
        return 0;
    if (strcmp(sub, sup) == 0)
        return 1;
    if (sub[0] != '[' || sup[0] != '[')
        return 0;
    if (sub[1] == '[' && sup[1] == '[')
        return array_binary_is_subtype(vm, sub + 1, sup + 1);
    if (sub[1] == '[' && sup[1] == 'L')
    {
        /* 多维数组的组件本身是数组类，它可赋给 Object/Cloneable/Serializable 的组件位置 */
        const char *pe = strchr(sup + 2, ';');
        if (!pe)
            return 0;
        size_t pn = (size_t)(pe - (sup + 2));
        return (pn == 16 && strncmp(sup + 2, "java/lang/Object", 16) == 0) ||
               (pn == 19 && strncmp(sup + 2, "java/lang/Cloneable", 19) == 0) ||
               (pn == 20 && strncmp(sup + 2, "java/io/Serializable", 20) == 0);
    }
    if (sub[1] != 'L' || sup[1] != 'L')
        return 0;
    const char *se = strchr(sub + 2, ';');
    const char *pe = strchr(sup + 2, ';');
    if (!se || !pe)
        return 0;
    size_t sn = (size_t)(se - (sub + 2));
    size_t pn = (size_t)(pe - (sup + 2));
    char sname[256], pname[256];
    if (sn >= sizeof(sname) || pn >= sizeof(pname))
        return 0;
    memcpy(sname, sub + 2, sn);
    sname[sn] = 0;
    memcpy(pname, sup + 2, pn);
    pname[pn] = 0;
    if (strcmp(pname, "java/lang/Object") == 0)
        return 1;
    if (strcmp(sname, pname) == 0)
        return 1;
    /* 引导类（java/lang 下）同样走真实类层次（父类由 Bootstrap 从 build/rt/bootstrap 加载），
       不再对引导类名做特判——这正是 catch (java/lang/X) 能匹配的前提。 */
    LoadedClass *sc = cl_load(vm->loader, sname);
    LoadedClass *pc = cl_load(vm->loader, pname);
    if (!sc || !pc)
        return 0;
    return class_is_subtype(vm, sc, pc);
}

/* instanceof / checkcast：Object/String 特判；引用数组按组件子类型（协变）。
   target_lc 为调用点常量池缓存的类符号，可为 NULL；wk 为调用点缓存的良已知类型编号
   （0=非良已知），lc_tried 表示调用方已尝试 cl_load 且失败（避免重复 miss 查找）。 */
#define WKB(k) (1ULL << (k))
static int value_instanceof_cached(Vm *vm, const Value *val, const char *target,
                                   LoadedClass *target_lc, uint16_t wk, int lc_tried)
{
    if (!target || val->kind == VAL_NULL)
        return 0;
    if (val->kind != VAL_REF)
        return 0;
    Obj *o = heap_get(vm, val->data);
    if (!o)
        return 0;
    if (o->kind == OBJ_INSTANCE && o->inst_class)
    {
        if (target[0] == '[')
            return 0;
        if (wk == WK_JAVA_LANG_OBJECT)
            return 1;
        LoadedClass *lc = target_lc;
        if (!lc)
        {
            if (lc_tried)
                return 0;
            lc = cl_load(vm->loader, target);
        }
        if (!lc)
            return 0;
        return class_is_subtype(vm, o->inst_class, lc);
    }
    if (o->kind == OBJ_STRING)
    {
        if (target[0] == '[')
            return 0;
        if (wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_STRING ||
            wk == WK_JAVA_IO_SERIALIZABLE || wk == WK_JAVA_LANG_COMPARABLE)
            return 1;
        LoadedClass *t = target_lc;
        if (!t)
        {
            if (lc_tried)
                return 0;
            t = vm->loader ? cl_load(vm->loader, target) : NULL;
        }
        if (!t)
            return 0;
        LoadedClass *sc = vm->loader ? cl_load(vm->loader, "java/lang/String") : NULL;
        return sc ? class_is_subtype(vm, sc, t) : 0;
    }
    if (o->kind == OBJ_PROXY)
    {
        if (target[0] == '[')
            return 0;
        return proxy_implements(vm, o, target, target_lc);
    }
    if (wk == 0)
    {
        /* 非良已知名字（含数组描述符、业务类）：轻量对象各分支仅对固定名字集合返回真 */
        if (o->kind == OBJ_ANNOTATION)
            return o->elem_cls && strcmp(target, o->elem_cls) == 0;
        if (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
            o->kind == OBJ_METHOD_HANDLE || o->kind == OBJ_LOOKUP ||
            o->kind == OBJ_VAR_HANDLE || o->kind == OBJ_EMPTY_ITERABLE ||
            o->kind == OBJ_EMPTY_ITERATOR)
        {
            if (target[0] == '[')
                return 0;
            if (o->inst_class)
            {
                LoadedClass *t = target_lc ? target_lc : cl_load(vm->loader, target);
                return t ? class_is_subtype(vm, o->inst_class, t) : 0;
            }
            return 0;
        }
        if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind))
        {
            if (target[0] != '[')
                return 0;
            char buf[256];
            const char *mine = obj_array_binary_name(o, buf, sizeof(buf));
            if (!mine)
                return 0;
            return array_binary_is_subtype(vm, mine, target);
        }
        return 0;
    }
    switch (o->kind)
    {
    case OBJ_GTYPE:
    {
        if (wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_REFLECT_TYPE ||
            wk == WK_JAVA_IO_SERIALIZABLE)
            return 1;
        if (o->native_aux == GT_PARAM)
            return wk == WK_JAVA_LANG_REFLECT_PARAMETERIZEDTYPE;
        if (o->native_aux == GT_ARRAY)
            return wk == WK_JAVA_LANG_REFLECT_GENERICARRAYTYPE;
        if (o->native_aux == GT_WILDCARD)
            return wk == WK_JAVA_LANG_REFLECT_WILDCARDTYPE;
        if (o->native_aux == GT_VAR)
            return wk == WK_JAVA_LANG_REFLECT_TYPEVARIABLE ||
                   wk == WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT;
        return 0;
    }
    case OBJ_STRING:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_STRING;
    case OBJ_SYS_PROPS:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_UTIL_PROPERTIES ||
               wk == WK_JAVA_UTIL_HASHTABLE || wk == WK_JAVA_UTIL_MAP ||
               wk == WK_JAVA_UTIL_DICTIONARY || wk == WK_JAVA_LANG_CLONEABLE ||
               wk == WK_JAVA_IO_SERIALIZABLE;
    case OBJ_ENV_MAP:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_UTIL_MAP ||
               wk == WK_JAVA_IO_SERIALIZABLE;
    case OBJ_ANNOTATION:
        if (wk == WK_JAVA_LANG_OBJECT ||
            wk == WK_JAVA_LANG_ANNOTATION_ANNOTATION)
            return 1;
        return o->elem_cls && strcmp(target, o->elem_cls) == 0;
    case OBJ_METHOD:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_REFLECT_METHOD ||
               wk == WK_JAVA_LANG_REFLECT_EXECUTABLE || wk == WK_JAVA_LANG_REFLECT_ACCESSIBLEOBJECT ||
               wk == WK_JAVA_LANG_REFLECT_MEMBER || wk == WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT ||
               wk == WK_JAVA_LANG_REFLECT_GENERICDECLARATION;
    case OBJ_CONSTRUCTOR:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_REFLECT_CONSTRUCTOR ||
               wk == WK_JAVA_LANG_REFLECT_EXECUTABLE || wk == WK_JAVA_LANG_REFLECT_ACCESSIBLEOBJECT ||
               wk == WK_JAVA_LANG_REFLECT_MEMBER || wk == WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT ||
               wk == WK_JAVA_LANG_REFLECT_GENERICDECLARATION;
    case OBJ_FIELD:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_REFLECT_FIELD ||
               wk == WK_JAVA_LANG_REFLECT_ACCESSIBLEOBJECT || wk == WK_JAVA_LANG_REFLECT_MEMBER ||
               wk == WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT;
    case OBJ_PARAMETER:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_REFLECT_PARAMETER ||
               wk == WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT;
    case OBJ_ANNOTATED_TYPE:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_REFLECT_ANNOTATEDTYPE ||
               wk == WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT;
    case OBJ_PATH:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_NIO_FILE_PATH ||
               wk == WK_JAVA_LANG_COMPARABLE || wk == WK_JAVA_LANG_ITERABLE ||
               wk == WK_JAVA_NIO_FILE_WATCHABLE || wk == WK_SUN_NIO_FS_WINDOWSPATH;
    case OBJ_DIR_STREAM:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_NIO_FILE_DIRECTORYSTREAM ||
               wk == WK_JAVA_LANG_ITERABLE || wk == WK_JAVA_UTIL_ITERATOR ||
               wk == WK_JAVA_IO_CLOSEABLE || wk == WK_JAVA_LANG_AUTOCLOSEABLE;
    case OBJ_EMPTY_SET:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_UTIL_SET ||
               wk == WK_JAVA_UTIL_COLLECTION || wk == WK_JAVA_LANG_ITERABLE;
    case OBJ_URL_ENUM:
    case OBJ_EMPTY_ENUMERATION:
        /* ClassLoader.getResources()/getSystemResources() 的枚举结果
           （make_url_enum / OBJ_EMPTY_ENUMERATION）实现 java.util.Enumeration。 */
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_UTIL_ENUMERATION;
    case OBJ_SERVICE_LOADER:
        return wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_UTIL_SERVICELOADER ||
               wk == WK_JAVA_LANG_ITERABLE || wk == WK_JAVA_UTIL_ITERATOR;
    case OBJ_CLASS:
    case OBJ_METHOD_TYPE:
    case OBJ_METHOD_HANDLE:
    case OBJ_LOOKUP:
    case OBJ_VAR_HANDLE:
    case OBJ_EMPTY_ITERABLE:
    case OBJ_EMPTY_ITERATOR:
    {
        if (target[0] == '[')
            return 0;
        if (wk == WK_JAVA_LANG_OBJECT)
            return 1;
        uint16_t mine_wk = o->kind == OBJ_CLASS ? WK_JAVA_LANG_CLASS
                                                : (o->kind == OBJ_METHOD_TYPE      ? WK_JAVA_LANG_INVOKE_METHODTYPE
                                                   : o->kind == OBJ_METHOD_HANDLE  ? WK_JAVA_LANG_INVOKE_METHODHANDLE
                                                   : o->kind == OBJ_LOOKUP         ? WK_JAVA_LANG_INVOKE_METHODHANDLES_LOOKUP
                                                   : o->kind == OBJ_VAR_HANDLE     ? WK_JAVA_LANG_INVOKE_VARHANDLE
                                                   : o->kind == OBJ_EMPTY_ITERABLE ? WK_JAVA_UTIL_SERVICELOADER
                                                                                   : WK_JAVA_UTIL_ITERATOR);
        if (wk == mine_wk)
            return 1;
        LoadedClass *actual = o->inst_class;
        if (!actual)
        {
            const char *mine = o->kind == OBJ_CLASS ? "java/lang/Class"
                                                    : (o->kind == OBJ_METHOD_TYPE      ? "java/lang/invoke/MethodType"
                                                       : o->kind == OBJ_METHOD_HANDLE  ? "java/lang/invoke/MethodHandle"
                                                       : o->kind == OBJ_LOOKUP         ? "java/lang/invoke/MethodHandles$Lookup"
                                                       : o->kind == OBJ_VAR_HANDLE     ? "java/lang/invoke/VarHandle"
                                                       : o->kind == OBJ_EMPTY_ITERABLE ? "java/util/ServiceLoader"
                                                                                       : "java/util/Iterator");
            actual = cl_load(vm->loader, mine);
        }
        LoadedClass *t = target_lc;
        if (!t)
        {
            if (lc_tried)
                return 0;
            t = cl_load(vm->loader, target);
        }
        if (!actual || !t)
            return 0;
        return class_is_subtype(vm, actual, t);
    }
    default:
        break;
    }
    if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind))
    {
        if (wk == WK_JAVA_LANG_OBJECT || wk == WK_JAVA_LANG_CLONEABLE ||
            wk == WK_JAVA_IO_SERIALIZABLE)
            return 1;
        if (target[0] != '[')
            return 0;
        char buf[256];
        const char *mine = obj_array_binary_name(o, buf, sizeof(buf));
        if (!mine)
            return 0;
        return array_binary_is_subtype(vm, mine, target);
    }
    return 0;
}

int value_instanceof(Vm *vm, const Value *val, const char *target)
{
    uint16_t wk = (target && target[0] != '[') ? csg_well_known_id(target) : 0;
    return value_instanceof_cached(vm, val, target, NULL, wk, 0);
}

/* checkcast/instanceof 调用点单态缓存。只缓存普通实例；数组、JDK 元对象和
   解析失败目标继续走完整语义路径，避免把特殊 ObjKind 的硬编码判断短路掉。 */
int value_instanceof_ic(Vm *vm, const Value *val, const char *target,
                        LoadedClass *target_lc, CpClassRes *cr)
{
    LoadedClass *recv = NULL;
    if (val && val->kind == VAL_REF)
    {
        Obj *o = heap_get(vm, val->data);
        if (o && o->kind == OBJ_INSTANCE)
            recv = o->inst_class;
    }

    if (cr && recv && target_lc && cr->lc == target_lc)
    {
        if (cr->sub_ready && cr->sub_recv == recv)
            return cr->sub_result;
        for (int k = 0; k < 3; k++)
        {
            if (cr->sub_ready_alt[k] && cr->sub_recv_alt[k] == recv)
                return cr->sub_result_alt[k];
        }
    }

    uint16_t wk = 0;
    int lc_tried = 0;
    if (target && target[0] != '[')
    {
        if (cr)
        {
            if (!cr->wk_ready)
            {
                cr->wk = csg_well_known_id(target);
                cr->wk_ready = 1;
            }
            wk = cr->wk;
            lc_tried = cr->lc_miss;
        }
        else
        {
            wk = csg_well_known_id(target);
        }
    }
    int yes = value_instanceof_cached(vm, val, target, target_lc, wk, lc_tried);
    if (cr && recv && target_lc)
    {
        if (!cr->sub_ready)
        {
            cr->sub_ready = 1;
            cr->sub_recv = recv;
            cr->sub_result = (uint8_t)(yes ? 1 : 0);
        }
        else
        {
            int k = cr->sub_next % 3;
            cr->sub_next = (uint8_t)((k + 1) % 3);
            cr->sub_ready_alt[k] = 1;
            cr->sub_recv_alt[k] = recv;
            cr->sub_result_alt[k] = (uint8_t)(yes ? 1 : 0);
        }
    }
    return yes;
}

/* 统一对象模型：Class / MethodType / MethodHandle 元对象也携带 inst_class，
   与普通实例共享字段访问和方法分派路径。 */
LoadedClass *obj_meta_class(Vm *vm, Obj *o)
{
    if (!o)
        return NULL;
    if (o->inst_class)
        return o->inst_class;
    const char *name = NULL;
    switch (o->kind)
    {
    case OBJ_INSTANCE:
        name = o->inst_class ? o->inst_class->name : NULL;
        break;
    case OBJ_STRING:
        name = "java/lang/String";
        break;
    case OBJ_CLASS:
        name = "java/lang/Class";
        break;
    case OBJ_METHOD_TYPE:
        name = "java/lang/invoke/MethodType";
        break;
    case OBJ_METHOD_HANDLE:
        name = "java/lang/invoke/MethodHandle";
        break;
    case OBJ_LOOKUP:
        name = "java/lang/invoke/MethodHandles$Lookup";
        break;
    case OBJ_VAR_HANDLE:
        name = "java/lang/invoke/VarHandle";
        break;
    default:
        break;
    }
    if (!name || !vm->loader)
        return NULL;
    LoadedClass *lc = cl_load(vm->loader, name);
    if (!lc)
        return NULL;
    o->inst_class = lc;
    if (!o->slots && init_instance_slots(vm, o, lc) != 0)
    {
        o->inst_class = NULL;
        return NULL;
    }
    return lc;
}

Obj *instance_of(Vm *vm, const Value *v, const char *opname)
{
    if (v->kind == VAL_NULL)
    {
        fprintf(stderr, "csgv: null pointer in %s\n", opname ? opname : "instance op");
        return NULL;
    }
    if (v->kind != VAL_REF)
    {
        fprintf(stderr, "csgv: expected reference in %s\n", opname ? opname : "instance op");
        return NULL;
    }
    Obj *o = heap_get(vm, v->data);
    if (o && o->kind == OBJ_STRING)
    {
        /* 紧凑字符串被当作普通实例访问（字段读写、未内建的 String 方法等）：
           原地物化，后面按 OBJ_INSTANCE 正常处理 */
        if (string_materialize_real(vm, v->data) != 0)
            return NULL;
        o = heap_get(vm, v->data);
    }
    if (!o || !(o->kind == OBJ_INSTANCE || o->kind == OBJ_CLASS ||
                o->kind == OBJ_METHOD_TYPE || o->kind == OBJ_METHOD_HANDLE ||
                o->kind == OBJ_LOOKUP || o->kind == OBJ_VAR_HANDLE))
    {
        fprintf(stderr, "csgv: expected instance object in %s (kind=%d)\n",
                opname ? opname : "instance op", o ? (int)o->kind : -1);
        return NULL;
    }
    if (o->kind != OBJ_INSTANCE && !obj_meta_class(vm, o))
    {
        fprintf(stderr, "csgv: missing class metadata for object in %s\n",
                opname ? opname : "instance op");
        return NULL;
    }
    return o;
}

int intern_class_obj(Vm *vm, const char *binary_name)
{
    if (!vm || !binary_name)
        return -1;
    uint32_t hv = intern_str_hash(binary_name);
    int found = intern_tab_lookup_h(vm, vm->intern_cls_tab, vm->intern_cls_cap, 1,
                                    binary_name, hv);
    if (found >= 0)
    {
        return found;
    }
    int handle = heap_alloc(vm, OBJ_CLASS);
    if (handle < 0)
        return -1;
    char *copy = vm_dup_str(binary_name);
    if (!copy)
    {
        fprintf(stderr, "csgv: out of memory for Class\n");
        return -1;
    }
    (*heap_at(vm, handle)).text = copy;
    (*heap_at(vm, handle)).text_owned = 1;
    int ins = intern_tab_insert_h(vm, &vm->intern_cls_tab, &vm->intern_cls_cap,
                                  &vm->intern_cls_n, binary_name, handle, 1, hv);
    return ins;
}

static int intern_method_type(Vm *vm, const char *desc)
{
    if (!vm || !desc)
        return -1;
    for (uint32_t i = 0; i < vm->heap_used; i++)
    {
        Obj *o = (Obj *)((char *)vm->heap_base + (uint64_t)i * sizeof(Obj));
        if (o->kind == OBJ_METHOD_TYPE && o->text &&
            strcmp(o->text, desc) == 0)
        {
            return (int)i;
        }
    }
    int handle = heap_alloc(vm, OBJ_METHOD_TYPE);
    if (handle < 0)
        return -1;
    char *copy = vm_dup_str(desc);
    if (!copy)
    {
        fprintf(stderr, "csgv: out of memory for MethodType\n");
        return -1;
    }
    (*heap_at(vm, handle)).text = copy;
    (*heap_at(vm, handle)).text_owned = 1;
    return handle;
}

static int make_method_handle(Vm *vm, ClassFile *cf, uint16_t idx)
{
    uint8_t kind = 0;
    uint16_t ref = 0;
    if (cf_method_handle(cf, idx, &kind, &ref) != 0)
    {
        fprintf(stderr, "csgv: bad MethodHandle constant\n");
        return -1;
    }
    if (ref == 0 || ref >= cf->cp_count)
        return -1;
    CpEntry *re = &cf->cp[ref];
    const char *owner = NULL;
    const char *name = NULL;
    const char *desc = NULL;
    if (re->tag == 9 || re->tag == 10 || re->tag == 11)
    {
        owner = cf_ref_class_name(cf, ref);
        uint16_t nat = re->u.ref.name_and_type_index;
        if (nat == 0 || nat >= cf->cp_count || cf->cp[nat].tag != 12)
            return -1;
        name = cf_utf8(cf, cf->cp[nat].u.nat.name_index);
        desc = cf_utf8(cf, cf->cp[nat].u.nat.desc_index);
    }
    else
    {
        fprintf(stderr, "csgv: MethodHandle ref tag %d unsupported\n", re->tag);
        return -1;
    }
    if (!owner || !name || !desc)
        return -1;
    char buf[512];
    snprintf(buf, sizeof(buf), "kind=%u %s.%s:%s", (unsigned)kind, owner, name, desc);
    int handle = heap_alloc(vm, OBJ_METHOD_HANDLE);
    if (handle < 0)
        return -1;
    char *copy = vm_dup_str(buf);
    if (!copy)
    {
        fprintf(stderr, "csgv: out of memory for MethodHandle\n");
        return -1;
    }
    (*heap_at(vm, handle)).text = copy;
    (*heap_at(vm, handle)).text_owned = 1;
    return handle;
}

/* ConstantValue：Prepare 时写入静态槽（JVMS 4.7.2 / 5.4.2） */
static int apply_constantvalue(Vm *vm, LoadedClass *lc, int field_index, int si,
                               int nstatic)
{
    FieldInfo *fi = &lc->cf.fields[field_index];
    uint16_t cvi = fi->constantvalue_index;
    if (cvi == 0)
        return 0;
    if (cvi >= lc->cf.cp_count)
    {
        fprintf(stderr, "csgv: bad ConstantValue index\n");
        return -1;
    }
    const char *desc = cf_utf8(&lc->cf, fi->desc_index);
    if (!desc || !desc[0])
    {
        fprintf(stderr, "csgv: ConstantValue field missing descriptor\n");
        return -1;
    }
    CpEntry *e = &lc->cf.cp[cvi];
    if (desc[0] == 'I' || desc[0] == 'Z' || desc[0] == 'B' || desc[0] == 'C' ||
        desc[0] == 'S')
    {
        if (e->tag != 3)
        {
            fprintf(stderr, "csgv: ConstantValue type mismatch for int-like field\n");
            return -1;
        }
        lc->statics[si].kind = VAL_INT;
        lc->statics[si].data =
            (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo);
        return 0;
    }
    if (desc[0] == 'J')
    {
        if (e->tag != 5)
        {
            fprintf(stderr, "csgv: ConstantValue type mismatch for long field\n");
            return -1;
        }
        lc->statics[si].kind = VAL_LONG;
        lc->statics[si].ldata =
            ((int64_t)(uint64_t)e->u.lval.hi << 32) | (int64_t)(uint64_t)e->u.lval.lo;
        if (si + 1 < nstatic)
        {
            lc->statics[si + 1].kind = VAL_TOP;
            lc->statics[si + 1].data = 0;
        }
        return 0;
    }
    if (desc[0] == 'F')
    {
        if (e->tag != 4)
        {
            fprintf(stderr, "csgv: ConstantValue type mismatch for float field\n");
            return -1;
        }
        uint32_t bits =
            ((uint32_t)e->u.integer.hi << 16) | (uint32_t)e->u.integer.lo;
        float fv = 0.0f;
        memcpy(&fv, &bits, sizeof(fv));
        lc->statics[si].kind = VAL_FLOAT;
        lc->statics[si].fdata = fv;
        return 0;
    }
    if (desc[0] == 'D')
    {
        if (e->tag != 6)
        {
            fprintf(stderr, "csgv: ConstantValue type mismatch for double field\n");
            return -1;
        }
        uint64_t bits = ((uint64_t)e->u.lval.hi << 32) | (uint64_t)e->u.lval.lo;
        double dv = 0.0;
        memcpy(&dv, &bits, sizeof(dv));
        lc->statics[si].kind = VAL_DOUBLE;
        lc->statics[si].ddata = dv;
        if (si + 1 < nstatic)
        {
            lc->statics[si + 1].kind = VAL_TOP;
            lc->statics[si + 1].data = 0;
        }
        return 0;
    }
    if (strcmp(desc, "Ljava/lang/String;") == 0)
    {
        if (e->tag != 8)
        {
            fprintf(stderr, "csgv: ConstantValue type mismatch for String field\n");
            return -1;
        }
        int h = intern_string(vm, &lc->cf, cvi);
        if (h < 0)
            return -1;
        lc->statics[si].kind = VAL_REF;
        lc->statics[si].data = h;
        return 0;
    }
    fprintf(stderr, "csgv: unsupported ConstantValue descriptor %s\n", desc);
    return -1;
}

static int prepare_statics(Vm *vm, LoadedClass *lc)
{
    if (!lc)
        return -1;
    if (lc->statics)
        return 0;
    int nstatic = count_static_slots(&lc->cf);
    if (nstatic == 0)
    {
        lc->statics = NULL;
        return 0;
    }
    lc->statics = calloc((size_t)nstatic, sizeof(ClValue));
    if (!lc->statics)
    {
        fprintf(stderr, "csgv: out of memory initializing statics\n");
        return -1;
    }
    for (int i = 0; i < nstatic; i++)
    {
        lc->statics[i].kind = VAL_INT;
        lc->statics[i].data = 0;
    }
    for (uint16_t i = 0; i < lc->cf.fields_count; i++)
    {
        if (!(lc->cf.fields[i].access_flags & ACC_STATIC))
            continue;
        int si = static_slot_index(&lc->cf, (int)i);
        const char *desc = cf_utf8(&lc->cf, lc->cf.fields[i].desc_index);
        if (desc && desc[0] == 'J')
        {
            lc->statics[si].kind = VAL_LONG;
            lc->statics[si].ldata = 0;
            if (si + 1 < nstatic)
            {
                lc->statics[si + 1].kind = VAL_TOP;
                lc->statics[si + 1].data = 0;
            }
        }
        else if (desc && desc[0] == 'D')
        {
            lc->statics[si].kind = VAL_DOUBLE;
            lc->statics[si].ddata = 0.0;
            if (si + 1 < nstatic)
            {
                lc->statics[si + 1].kind = VAL_TOP;
                lc->statics[si + 1].data = 0;
            }
        }
        else if (desc && desc[0] == 'F')
        {
            lc->statics[si].kind = VAL_FLOAT;
            lc->statics[si].fdata = 0.0f;
        }
        else if (desc && (desc[0] == 'L' || desc[0] == '['))
        {
            lc->statics[si].kind = VAL_NULL;
            lc->statics[si].data = 0;
        }
        if (apply_constantvalue(vm, lc, (int)i, si, nstatic) != 0)
            return -1;
    }
    return 0;
}

/* ldc / ldc_w：Integer/Float/String/Class/MethodType/MethodHandle */
int push_ldc(Vm *vm, Frame *f, uint16_t idx)
{
    if (idx == 0 || idx >= f->clazz->cp_count)
        return -1;
    CpEntry *e = &f->clazz->cp[idx];
    CpClassRes *cr = (f->owner && &f->owner->cf == f->clazz)
                         ? cp_class_slot(f->owner, idx)
                         : NULL;
    if (cr && cr->ldc_ready && (e->tag == 7 || e->tag == 8 || e->tag == 16))
    {
        if (f->sp >= f->stack_cap)
            return -1;
        f->stack[f->sp++] = v_ref(cr->ldc_handle);
        return 0;
    }
    if (e->tag == 3)
    {
        f->stack[f->sp++] =
            v_int((int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
        return 0;
    }
    if (e->tag == 4)
    {
        uint32_t bits =
            ((uint32_t)e->u.integer.hi << 16) | (uint32_t)e->u.integer.lo;
        float fv = 0.0f;
        memcpy(&fv, &bits, sizeof(fv));
        f->stack[f->sp++] = v_float(fv);
        return 0;
    }
    if (e->tag == 8)
    {
        int handle = intern_string(vm, f->clazz, idx);
        if (handle < 0)
            return -1;
        if (cr)
        {
            cr->ldc_handle = handle;
            cr->ldc_ready = 1;
        }
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    if (e->tag == 7)
    {
        const char *name = cf_utf8(f->clazz, e->u.class_ref.name_index);
        if (!name)
        {
            fprintf(stderr, "csgv: bad Class constant\n");
            return -1;
        }
        int handle = intern_class_obj(vm, name);
        if (handle < 0)
            return -1;
        if (cr)
        {
            cr->ldc_handle = handle;
            cr->ldc_ready = 1;
        }
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    if (e->tag == 16)
    {
        const char *desc = cf_utf8(f->clazz, e->u.class_ref.name_index);
        if (!desc)
        {
            fprintf(stderr, "csgv: bad MethodType constant\n");
            return -1;
        }
        int handle = intern_method_type(vm, desc);
        if (handle < 0)
            return -1;
        if (cr)
        {
            cr->ldc_handle = handle;
            cr->ldc_ready = 1;
        }
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    if (e->tag == 15)
    {
        int handle = make_method_handle(vm, f->clazz, idx);
        if (handle < 0)
            return -1;
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    fprintf(stderr, "csgv: unsupported ldc constant (tag %d)\n", e->tag);
    return -1;
}

int make_enum_constants_array(Vm *vm, const char *raw)
{
    LoadedClass *self = NULL;
    if (raw && raw[0] && raw[0] != '[' && vm->loader)
        self = cl_load(vm->loader, raw);
    int count = 0;
    if (self && (self->cf.access_flags & ACC_ENUM))
    {
        if (ensure_initialized(vm, self) != 0)
            count = 0;
        else
        {
            for (uint16_t i = 0; i < self->cf.fields_count; i++)
            {
                uint16_t af = self->cf.fields[i].access_flags;
                if ((af & ACC_STATIC) && (af & 0x4000))
                    count++;
            }
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0)
        return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = count;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str((raw && raw[0] && raw[0] != '[') ? raw : "java/lang/Object");
    if (!ao->elem_cls)
        return -1;
    ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    if (!ao->refs)
        return -1;
    int outi = 0;
    if (self && count > 0)
    {
        for (uint16_t i = 0; i < self->cf.fields_count && outi < count; i++)
        {
            uint16_t af = self->cf.fields[i].access_flags;
            if (!((af & ACC_STATIC) && (af & 0x4000)))
                continue;
            int ss = static_slot_index(&self->cf, (int)i);
            if (ss >= 0 && self->statics && self->statics[ss].kind == VAL_REF)
                ao->refs[outi++] = self->statics[ss].data;
            else
                ao->refs[outi++] = -1;
        }
    }
    return ah;
}

#define FIELD_OBJ_CACHE_SIZE 4096u
typedef struct
{
    Vm *vm;
    LoadedClass *lc;
    int32_t fi;
    int32_t h;
} FieldObjCacheEnt;
static FieldObjCacheEnt g_field_obj_cache[FIELD_OBJ_CACHE_SIZE];

int make_field_obj(Vm *vm, LoadedClass *lc, int fi)
{
    if (!lc || fi < 0 || fi >= (int)lc->cf.fields_count)
        return -1;
    uint32_t slot = (uint32_t)((((uintptr_t)lc >> 4) ^ ((uintptr_t)fi * 2654435761u)) &
                               (FIELD_OBJ_CACHE_SIZE - 1u));
    FieldObjCacheEnt *ce = &g_field_obj_cache[slot];
    if (ce->vm == vm && ce->lc == lc && ce->fi == fi && ce->h >= 0)
        return ce->h;
    int h = heap_alloc(vm, OBJ_FIELD);
    if (h < 0)
        return -1;
    Obj *o = heap_at(vm, h);
    o->elem_cls = vm_dup_str(lc->name);
    o->text = cf_utf8(&lc->cf, lc->cf.fields[fi].name_index);
    o->field_desc = cf_utf8(&lc->cf, lc->cf.fields[fi].desc_index);
    o->length = fi;
    o->cp_index = lc->cf.fields[fi].access_flags;
    ce->vm = vm;
    ce->lc = lc;
    ce->fi = fi;
    ce->h = h;
    return h;
}

int make_field_array(Vm *vm, LoadedClass *lc, int public_only, int include_super)
{
    int hs[1024];
    int n = 0;
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = (include_super ? ensure_super(vm, c) : NULL))
    {
        for (uint16_t i = 0; i < c->cf.fields_count && n < 1024; i++)
        {
            uint16_t af = c->cf.fields[i].access_flags;
            if (public_only && !(af & ACC_PUBLIC))
                continue;
            int fh = make_field_obj(vm, c, (int)i);
            if (fh < 0)
                return -1;
            hs[n++] = fh;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0)
        return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_FIELD;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Field");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs)
        return -1;
    for (int i = 0; i < n; i++)
        ao->refs[i] = hs[i];
    return ah;
}

int field_find_by_name(Vm *vm, LoadedClass *lc, const char *name,
                       int public_only, int include_super,
                       LoadedClass **out_owner, int *out_fi)
{
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = (include_super ? ensure_super(vm, c) : NULL))
    {
        for (uint16_t i = 0; i < c->cf.fields_count; i++)
        {
            uint16_t af = c->cf.fields[i].access_flags;
            if (public_only && !(af & ACC_PUBLIC))
                continue;
            const char *fn = cf_utf8(&c->cf, c->cf.fields[i].name_index);
            if (fn && name && strcmp(fn, name) == 0)
            {
                if (out_owner)
                    *out_owner = c;
                if (out_fi)
                    *out_fi = (int)i;
                return 0;
            }
        }
    }
    return -1;
}

int push_clvalue_for_desc(Frame *f, const char *desc, const ClValue *cv, int vm_kind, int data)
{
    if (!desc)
        return -1;
    char t = desc[0];
    if (t == 'J')
        return push_long(f, cv ? cv->ldata : 0);
    if (t == 'D')
        return push_double(f, cv ? cv->ddata : 0.0);
    if (t == 'F')
    {
        if (f->sp >= f->stack_cap)
            return -1;
        f->stack[f->sp++] = v_float(cv ? cv->fdata : 0.0f);
        return 0;
    }
    if (t == 'L' || t == '[')
    {
        if (f->sp >= f->stack_cap)
            return -1;
        int is_ref = cv ? (cv->kind == VAL_REF) : (vm_kind == VAL_REF);
        int val = cv ? cv->data : data;
        f->stack[f->sp++] = is_ref ? v_ref(val) : v_null();
        return 0;
    }
    if (f->sp >= f->stack_cap)
        return -1;
    f->stack[f->sp++] = v_int(cv ? cv->data : data);
    return 0;
}

int desc_to_class_name(const char *desc, char *buf, size_t cap)
{
    if (!desc || !desc[0])
        return -1;
    if (desc[0] == 'L')
    {
        const char *e = strchr(desc, ';');
        if (!e)
            return -1;
        size_t n = (size_t)(e - desc - 1);
        if (n + 1 > cap)
            return -1;
        memcpy(buf, desc + 1, n);
        buf[n] = 0;
        return 0;
    }
    if (desc[0] == '[')
    {
        size_t n = strlen(desc);
        if (n + 1 > cap)
            return -1;
        memcpy(buf, desc, n + 1);
        return 0;
    }
    const char *map = desc[0] == 'Z' ? "boolean" : desc[0] == 'B' ? "byte"
                                               : desc[0] == 'C'   ? "char"
                                               : desc[0] == 'S'   ? "short"
                                               : desc[0] == 'I'   ? "int"
                                               : desc[0] == 'J'   ? "long"
                                               : desc[0] == 'F'   ? "float"
                                               : desc[0] == 'D'   ? "double"
                                                                  : "void";
    snprintf(buf, cap, "%s", map);
    return 0;
}

int exec_loop(Vm *vm, int min_frames);

/* 带 @IntrinsicCandidate 的 JDK 方法改走原生注册表（实现见 native_bignum）。
   必须与 NATIVES 中的条目一一对应：打上 ACC_NATIVE 后查不到实现会落入 lenient 桩。 */
static const struct
{
    const char *owner, *name, *desc;
} BIGNUM_INTRINSICS[] = {
    {"java/math/BigInteger", "implMultiplyToLen", "([II[II[I)[I"},
    {"java/math/BigInteger", "implSquareToLen", "([II[II)[I"},
    {"java/math/BigInteger", "implMulAdd", "([I[IIII)I"},
    {"java/math/BigInteger", "addOne", "([IIII)I"},
    {"java/math/BigInteger", "shiftLeftImplWorker", "([I[IIII)V"},
    {"java/math/BigInteger", "implMontgomeryMultiply", "([I[I[IIJ[I)[I"},
    {"java/math/BigInteger", "implMontgomerySquare", "([I[IIJ[I)[I"},
    {"java/math/MutableBigInteger", "mulsub", "([I[IIII)I"},
};

static void mark_intrinsics(LoadedClass *lc)
{
    if (!lc->name || strncmp(lc->name, "java/math/", 10) != 0)
        return;
    if (getenv("CSG_NO_INTRINSICS"))
        return;
    for (uint16_t i = 0; i < lc->cf.methods_count; i++)
    {
        MethodInfo *mi = &lc->cf.methods[i];
        const char *mn = cf_utf8(&lc->cf, mi->name_index);
        const char *md = cf_utf8(&lc->cf, mi->desc_index);
        if (!mn || !md)
            continue;
        for (size_t k = 0; k < sizeof(BIGNUM_INTRINSICS) / sizeof(BIGNUM_INTRINSICS[0]); k++)
        {
            if (strcmp(BIGNUM_INTRINSICS[k].owner, lc->name) == 0 &&
                strcmp(BIGNUM_INTRINSICS[k].name, mn) == 0 &&
                strcmp(BIGNUM_INTRINSICS[k].desc, md) == 0)
            {
                mi->access_flags |= ACC_NATIVE;
                break;
            }
        }
    }
}

/* 准备：分配静态槽默认值；不跑 <clinit>。幂等。 */
int ensure_prepared(Vm *vm, LoadedClass *lc)
{
    if (!lc)
        return -1;
    if (lc->prep_state == CL_PREP_DONE)
        return 0;
    mark_intrinsics(lc);
    if (prepare_statics(vm, lc) != 0)
        return -1;
    lc->prep_state = CL_PREP_DONE;
    return 0;
}

static unsigned long clinit_current_thread_id(void)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    return (unsigned long)GetCurrentThreadId();
#else
    return 0;
#endif
}

static void clinit_wait_other_thread(Vm *vm, LoadedClass *lc, unsigned long me)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    int token = vm_block_begin(vm);
    while (lc->init_state == CL_INIT_BUSY && lc->init_owner != me)
        Sleep(1);
    if (token)
        vm_block_end(vm, token);
#else
    (void)vm;
    (void)lc;
    (void)me;
#endif
}

int ensure_initialized(Vm *vm, LoadedClass *lc)
{
    if (!vm || !lc)
        return -1;
    if (lc->init_state == CL_INIT_DONE)
        return 0;
    if (lc->init_state == 2)
        return -1; /* 初始化失败 */

    unsigned long me = clinit_current_thread_id();
    if (lc->init_state == CL_INIT_BUSY)
    {
        if (lc->init_owner == me)
            return 0; /* 同线程递归初始化：使用默认值 */
        while (lc->init_state == CL_INIT_BUSY)
        {
            if (lc->init_owner == me)
                return 0;
            clinit_wait_other_thread(vm, lc, me);
        }
        if (lc->init_state == CL_INIT_DONE)
            return 0;
        if (lc->init_state == 2)
            return -1;
    }

    if (ensure_prepared(vm, lc) != 0)
        return -1;

    /* JLS 12.4：先初始化直接超类（java/lang/Object 无超类） */
    if (lc->cf.super_class != 0 && lc->cf.super_class < lc->cf.cp_count &&
        lc->cf.cp[lc->cf.super_class].tag == 7)
    {
        const char *sname = cf_utf8(&lc->cf,
                                    lc->cf.cp[lc->cf.super_class].u.class_ref.name_index);
        if (sname && sname[0])
        {
            /* 引导类（java/lang 下）与普通类同一套规则：加载并初始化父类。
               java/lang/Object 由 VM 合成，同样走这里。 */
            LoadedClass *sup = cl_load(vm->loader, sname);
            if (!sup)
                return -1;
            int sr = ensure_initialized(vm, sup);
            if (sr == 2)
                return 2;
            if (sr != 0)
                return -1;
        }
    }

    lc->init_owner = me;
    lc->init_state = CL_INIT_BUSY;

    const MethodInfo *clinit = cf_find_method_named(&lc->cf, "<clinit>");
    if (clinit && clinit->code)
    {
        if (getenv("CSG_DEBUG_CLINIT"))
        {
            extern long g_cl_find_calls, g_cl_find_iters;
            fprintf(stderr, "[clinit t=%.2f fc=%ld fi=%ld] %s\n", (double)clock() / CLOCKS_PER_SEC, g_cl_find_calls, g_cl_find_iters, cp_class_utf8(&lc->cf, lc->cf.this_class));
        }
        if (vm->frame_count >= FRAME_CAP)
        {
            fprintf(stderr, "csgv: call stack overflow in <clinit>\n");
            lc->init_state = 2;
            lc->init_owner = 0;
            return -1;
        }
        int base = vm->frame_count;
        Frame nf;
        memset(&nf, 0, sizeof(nf));
        if (frame_alloc_slots(&nf, clinit) != 0)
        {
            lc->init_state = 2;
            lc->init_owner = 0;
            return -1;
        }
        nf.method = clinit;
        nf.clazz = &lc->cf;
        nf.owner = lc;
        nf.code = clinit->code;
        nf.code_len = clinit->code_len;
        nf.pc = 0;
        nf.sp = 0;
        nf.sync_handle = -1;
        nf.is_clinit = 1;
        nf.caller_at = vm->cur_at;
        if (frame_enter_sync(vm, &nf) != 0)
        {
            frame_release(&nf);
            lc->init_state = 2;
            lc->init_owner = 0;
            return -1;
        }
        vm->frames[vm->frame_count++] = nf;
        if (exec_loop(vm, base) != 0)
        {
            lc->init_state = 2;
            lc->init_owner = 0;
            return -1;
        }
        if (getenv("CSG_TRACE_ONREF") && (vm->pending_clinit_exc || vm->frame_count < base))
            fprintf(stderr, "[x-clinit] %s fc=%d base=%d pend=%d\n", cp_class_utf8(&lc->cf, lc->cf.this_class), vm->frame_count, base, vm->pending_clinit_exc);
        if (vm->pending_clinit_exc)
        {
            vm->pending_clinit_exc = 0;
            lc->init_state = 2;
            lc->init_owner = 0;
            Value exc = vm->pending_exc;
            int rr = throw_exception_at(vm, exc, nf.caller_at);
            if (rr == 0)
                return 2;
            return -1;
        }
    }

    lc->init_state = CL_INIT_DONE;
    lc->init_owner = 0;
    return 0;
}

CsgvThreadState *g_threads;
static Vm *g_watch_vm = NULL;
#if defined(_WIN32) || defined(__CYGWIN__)
static DWORD WINAPI csgv_watchdog_thread(LPVOID arg)
{
    (void)arg;
    for (;;)
    {
        Sleep(15000);
        Vm *vm = g_watch_vm;
        if (!vm)
            continue;
        int fc = vm->frame_count;
        if (getenv("CSG_WATCHDOG_THREADS"))
        {
            fprintf(stderr, "[watchdog-threads] vm_fc=%d\n", fc);
            for (CsgvThreadState *ts = g_threads; ts; ts = ts->next)
            {
                fprintf(stderr, "  [thread] obj=%d main=%d alive=%d lock=%d saved_fc=%d os=%p\n",
                        ts->thread_obj, ts->is_main, ts->alive, ts->holds_lock,
                        ts->frame_count, (void *)ts->os_thread);
                int sn = ts->frame_count < 20 ? ts->frame_count : 20;
                for (int ti = ts->frame_count - 1; ti >= 0 && ti >= ts->frame_count - sn; ti--)
                {
                    Frame *tf = &ts->frames[ti];
                    const char *tcn = (tf->owner && tf->owner->name) ? tf->owner->name : "?";
                    const char *tmn = (tf->method && tf->clazz) ? cf_utf8(tf->clazz, tf->method->name_index) : "?";
                    fprintf(stderr, "      #%s.%s pc=%u sp=%d\n", tcn, tmn ? tmn : "?", tf->pc, tf->sp);
                }
            }
            fflush(stderr);
        }
        if (fc <= 0 || fc > FRAME_CAP)
        {
            fprintf(stderr, "[watchdog] fc=%d\n", fc);
            fflush(stderr);
            continue;
        }
        int n = fc < 30 ? fc : 30;
        fprintf(stderr, "[watchdog] fc=%d top=%d heap=%d intern_str=%d\n",
                fc, n, vm->heap_count, vm->intern_str_n);
        fprintf(stderr, "  alloc kinds:");
        for (int k = 0; k < 64; k++)
            if (g_heap_alloc_by_kind[k])
                fprintf(stderr, " %d=%ld", k, g_heap_alloc_by_kind[k]);
        fprintf(stderr, "\n");
        for (int di = fc - 1; di >= fc - n; di--)
        {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
            if (df->pc <= df->code_len)
                fprintf(stderr, "    #%s.%s pc=%u op=%02x sp=%d\n", dcn, dmn ? dmn : "?", df->pc,
                        (df->pc < df->code_len) ? df->code[df->pc] : 0, df->sp);
        }
        if (prof_enabled())
            prof_dump();
        fflush(stderr);
    }
    return 0;
}
#endif

int execute(Vm *vm)
{
    if (getenv("CSG_WATCHDOG") && !g_watch_vm)
    {
        g_watch_vm = vm;
#if defined(_WIN32) || defined(__CYGWIN__)
        CreateThread(NULL, 0, csgv_watchdog_thread, NULL, 0, NULL);
#endif
    }
    int r = exec_loop(vm, 0);
    if (r != 0)
    {
        int dump_n = 12;
        const char *denv = getenv("CSG_FATAL_FRAMES");
        if (denv && denv[0])
            dump_n = atoi(denv);
        fprintf(stderr, "[fatal] exec_loop returned %d frames=%d\n", r, vm->frame_count);
        for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - dump_n; di--)
        {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
            fprintf(stderr, "    #%s.%s pc=%u sp=%d op=%02x locals_cap=%d\n", dcn, dmn ? dmn : "?", df->pc, df->sp, (df->pc < df->code_len) ? df->code[df->pc] : 0, df->locals_cap);
        }
    }
    return r;
}

int exec_fail_dbg(Vm *vm, int line)
{
    if (getenv("CSG_EXEC_FAIL") && vm && vm->frame_count > 0)
    {
        Frame *f = &vm->frames[vm->frame_count - 1];
        const char *cn = (f->owner && f->owner->name) ? f->owner->name : "?";
        const char *mn = (f->method && f->clazz) ? cf_utf8(f->clazz, f->method->name_index) : "?";
        fprintf(stderr, "[exec-fail] line=%d fc=%d top=%s.%s pc=%u code_len=%u sp=%d stack_cap=%d locals_cap=%d\n", line, vm->frame_count, cn, mn ? mn : "?", f->pc, f->code_len, f->sp, f->stack_cap, f->locals_cap);
        fflush(stderr);
    }
    return -1;
}

/* 入口帧的参数没有调用者传值 */
static void init_root_params(Vm *vm, Frame *f, const MethodInfo *m, ClassFile *cf)
{
    const char *desc = cf_utf8(cf, m->desc_index);
    const char *p = desc ? strchr(desc, '(') : NULL;
    if (!p)
        return;
    p++;
    int slot = 0;
    while (*p && *p != ')' && slot < f->locals_cap)
    {
        int dims = 0;
        int is_ref = 0;
        char elem = 0;
        while (*p == '[')
        {
            p++;
            dims++;
        }
        elem = *p;
        if (*p == 'L')
        {
            is_ref = 1;
            while (*p && *p != ';')
                p++;
            if (*p == ';')
                p++;
        }
        else if (*p)
        {
            p++;
        }
        if (dims > 0)
        {
            /* 数组参数给空数组而不是 null：java 启动 main 时 args 恒非 null，
               长度可以是 0，访问 args.length 才是合法的。 */
            ObjKind kind = OBJ_STRING_ARRAY;
            if (elem == 'I')
                kind = OBJ_INT_ARRAY;
            else if (elem == 'B')
                kind = OBJ_BYTE_ARRAY;
            else if (elem == 'C')
                kind = OBJ_CHAR_ARRAY;
            else if (elem == 'S')
                kind = OBJ_SHORT_ARRAY;
            else if (elem == 'J')
                kind = OBJ_LONG_ARRAY;
            else if (elem == 'F')
                kind = OBJ_FLOAT_ARRAY;
            else if (elem == 'D')
                kind = OBJ_DOUBLE_ARRAY;
            int h = heap_alloc(vm, kind);
            if (h < 0)
            {
                f->locals[slot++] = v_null();
                continue;
            }
            (*heap_at(vm, h)).length = 0;
            if (kind == OBJ_LONG_ARRAY)
            {
                (*heap_at(vm, h)).longs = calloc(1, sizeof(int64_t));
                if (!(*heap_at(vm, h)).longs)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            }
            else if (kind == OBJ_FLOAT_ARRAY)
            {
                (*heap_at(vm, h)).floats = calloc(1, sizeof(float));
                if (!(*heap_at(vm, h)).floats)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            }
            else if (kind == OBJ_DOUBLE_ARRAY)
            {
                (*heap_at(vm, h)).doubles = calloc(1, sizeof(double));
                if (!(*heap_at(vm, h)).doubles)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            }
            f->locals[slot++] = v_ref(h);
        }
        else
        {
            f->locals[slot++] = is_ref ? v_null() : v_int(0);
        }
    }
}

/* 从入口路径推断默认 classpath（文件所在目录；纯类名则用 "."） */
static void default_cp_from_entry(const char *entry, char *buf, size_t cap)
{
    if (!entry || !buf || cap == 0)
        return;
    const char *slash = strrchr(entry, '/');
    const char *bslash = strrchr(entry, '\\');
    const char *sep = NULL;
    if (slash && bslash)
        sep = slash > bslash ? slash : bslash;
    else
        sep = slash ? slash : bslash;
    if (!sep)
    {
        snprintf(buf, cap, ".");
        return;
    }
    size_t n = (size_t)(sep - entry);
    if (n == 0)
        n = 1; /* "/" 根 */
    if (n >= cap)
        n = cap - 1;
    memcpy(buf, entry, n);
    buf[n] = 0;
}

static int vm_run_once(const char *classpath, const char *entry, int trace)
{
    if (!entry)
        return -1;
#if defined(_WIN32) || defined(__CYGWIN__)
    g_nio_server_bound = 0;
#endif

    char cp_buf[1024];
    const char *cp = classpath;
    if (!cp || !cp[0])
    {
        default_cp_from_entry(entry, cp_buf, sizeof(cp_buf));
        cp = cp_buf;
    }

    /* 创建类加载器 */
    ClassLoader *loader = cl_create(cp);
    if (!loader)
    {
        fprintf(stderr, "csgv: cannot create class loader\n");
        return -1;
    }

    /* 加载类 */
    int entry_is_path = 0;
    {
        size_t n = strlen(entry);
        if ((n > 6 && strcmp(entry + n - 6, ".class") == 0) ||
            strchr(entry, '/') || strchr(entry, '\\'))
        {
            entry_is_path = 1;
        }
    }
    LoadedClass *main_lc = NULL;
    if (entry_is_path)
        main_lc = cl_load_file(loader, entry);
    if (!main_lc && !strchr(entry, '/') && !strchr(entry, '\\'))
    {
        /* CLI dotted form: demo.R1Application -> demo/R1Application */
        char binary[1024];
        size_t n = strlen(entry);
        if (n > 0 && n < sizeof(binary))
        {
            for (size_t i = 0; i <= n; i++)
            {
                binary[i] = (entry[i] == '.') ? '/' : entry[i];
            }
            main_lc = cl_load(loader, binary);
        }
    }
    if (!main_lc && !entry_is_path)
        main_lc = cl_load(loader, entry);
    if (!main_lc)
    {
        cl_free(loader);
        return -1;
    }

    /* 查找 main 方法 */
    const MethodInfo *m = cf_find_method_named(&main_lc->cf, "main");
    if (!m || !m->code)
    {
        fprintf(stderr, "csgv: no main method in %s\n",
                main_lc->name ? main_lc->name : entry);
        cl_free(loader);
        return -1;
    }

    Vm vm;
    memset(&vm, 0, sizeof(vm));
    vm.system_classloader_h = -1;
    vm.loader = loader;
    vm.classpath = cp;
    load_app_properties(cp);
    vm.trace = trace;
    csit_reset_run();

    if (ensure_initialized(&vm, main_lc) != 0)
    {
        heap_release(&vm);
        cl_free(loader);
        return -1;
    }

    Frame *root = &vm.frames[0];
    memset(root, 0, sizeof(*root));
    if (frame_alloc_slots(root, m) != 0)
    {
        heap_release(&vm);
        cl_free(loader);
        return -1;
    }
    root->method = m;
    root->clazz = &main_lc->cf;
    root->owner = main_lc;
    root->code = m->code;
    root->code_len = m->code_len;
    root->pc = 0;
    root->sp = 0;
    root->sync_handle = -1;
    root->sync_class = NULL;
    vm.frame_count = 1;
    init_root_params(&vm, root, m, &main_lc->cf);
    if (frame_enter_sync(&vm, root) != 0)
    {
        frame_release(root);
        vm.frame_count = 0;
        heap_release(&vm);
        cl_free(loader);
        return -1;
    }

#if defined(_WIN32) || defined(__CYGWIN__)
    csgv_sched_begin_main(&vm);
#endif
    int rc = execute(&vm);
    csit_dump_stats_if_enabled();
    if (prof_enabled())
        prof_dump();
    for (int i = 0; i < vm.frame_count; i++)
        frame_release(&vm.frames[i]);
    vm.frame_count = 0;
    frame_cache_free(&vm);
#if defined(_WIN32) || defined(__CYGWIN__)
    if (rc == 0)
    {
        r3_ensure_routes(&vm);
        if (g_r3_route_count > 0 || (!r3_legacy_enabled() && g_nio_server_bound > 0))
        {
            if (r3_legacy_enabled())
            {
                fprintf(stderr, "[r3-stage] startup pipeline=transition-legacy transport=c-http-thread connector=fake-nio legacy=1 routes=%d\n",
                        g_r3_route_count);
                fflush(stderr);
                start_r3_http_server_once();
                /* legacy 过渡路径也必须等待请求/显式停止，不能 15 秒超时后释放共享堆，
                   否则后台 Tomcat 线程仍在使用已释放对象，会出现大量非法 handle/字节码错误。 */
                while (!g_r3_stopping)
                {
                    csgv_serve_http_from_vm(&vm);
                    if (g_r3_http_served)
                    {
                        g_r3_stopping = 1;
                        Sleep(50);
                        ExitProcess(0);
                    }
                    int _tk = vm_block_begin(&vm);
                    Sleep(50);
                    vm_block_end(&vm, _tk);
                }
            }
            else
            {
                fprintf(stderr, "[r3-stage] startup pipeline=native-connector transport=nio-endpoint connector=native legacy=0 routes=%d\n",
                        g_r3_route_count);
                fflush(stderr);
                /* native 模式下主线程持续让出 VM 锁，等待后台 Tomcat/NIO 线程处理请求；
                   进程由外部探针或 g_r3_stopping 结束，不能在空闲超时后释放共享堆。 */
                while (!g_r3_stopping)
                {
                    int _tk = vm_block_begin(&vm);
                    Sleep(100);
                    vm_block_end(&vm, _tk);
                }
            }
        }
    }
    int _remain_threads = csgv_stop_java_threads(&vm);
    if (_remain_threads > 0)
    {
        /* 仍有后台线程阻塞在原生等待中：此时释放共享堆会让它们随后访问
           已释放对象，强行 TerminateThread 又可能破坏 C 堆锁。直接让进程
           带着当前退出码结束，由 OS 回收全部线程与内存。 */
        if (getenv("CSG_DEBUG_EXIT"))
            fprintf(stderr, "[exit] %d background thread(s) still alive, skip heap release, rc=%d\n", _remain_threads, rc);
        csit_dump_stats_if_enabled();
        fflush(stdout);
        fflush(stderr);
#if defined(__CYGWIN__)
        /* Cygwin 下 Windows API ExitProcess 不会把退出码正确回传给父进程，统一用 _exit。 */
        _exit(rc >= 0 ? rc : 1);
#else
        ExitProcess((UINT)(rc >= 0 ? rc : 1));
#endif
    }
#endif
    heap_release(&vm);
    cl_free(loader);
    return rc;
}

static int csg_vm_run_class(csg_vm_t *self, const char *classpath,
                            const char *entry)
{
    if (!self)
        return -1;
    self->last_status = vm_run_once(classpath, entry, self->trace);
    return self->last_status;
}

static int csg_vm_run(csg_vm_t *self, const char *entry)
{
    if (!self)
        return -1;
    return self->run_class(self, self->classpath, entry);
}

static int csg_vm_set_classpath(csg_vm_t *self, const char *classpath)
{
    char *copied;
    if (!self)
        return -1;
    copied = vm_dup_str(classpath);
    if (classpath && !copied)
        return -1;
    free(self->classpath);
    self->classpath = copied;
    return 0;
}

static void csg_vm_set_trace(csg_vm_t *self, int trace)
{
    if (self)
        self->trace = trace ? 1 : 0;
}

csg_vm_t *csg_vm_create(const char *classpath, int trace)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    {
        extern unsigned int __stdcall timeBeginPeriod(unsigned int);
        timeBeginPeriod(1);
    }
#endif
    csg_vm_t *vm = calloc(1, sizeof(*vm));
    if (!vm)
        return NULL;

    vm->trace = trace ? 1 : 0;
    vm->last_status = 0;
    vm->run_class = csg_vm_run_class;
    vm->run = csg_vm_run;
    vm->set_classpath = csg_vm_set_classpath;
    vm->set_trace = csg_vm_set_trace;
    vm->destroy = csg_vm_destroy;

    if (csg_vm_set_classpath(vm, classpath) != 0)
    {
        free(vm);
        return NULL;
    }
    return vm;
}

void csg_vm_destroy(csg_vm_t *vm)
{
    if (!vm)
        return;
    free(vm->classpath);
    vm->classpath = NULL;
    free(vm);
}

int vm_run_class(const char *classpath, const char *entry, int trace)
{
    csg_vm_t *vm = csg_vm_create(classpath, trace);
    int rc;
    if (!vm)
        return vm_run_once(classpath, entry, trace);
    rc = vm->run_class(vm, classpath, entry);
    vm->destroy(vm);
    return rc;
}
