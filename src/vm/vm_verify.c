/* StackMapTable 驱动的方法级类型检查（Split Verifier 的轻量实现）。
 *
 * 目标不是替代完整字节码验证器，而是给解释器快循环/CSIT 提供可证明的
 * 静态槽位类型：
 *   - 以 StackMapTable 的基本块帧为入口状态，块内按 opcode 线性传播类型；
 *   - 只检查 kind/category（INT/FLOAT/LONG/DOUBLE/REF/NULL/TOP）与栈深度，
 *     不做类层次可赋值性检查；
 *   - 无 StackMapTable、旧版 class、jsr/ret、帧非法或检查失败的方法一律
 *     标记 verify_state=-1，调用方回退到原有动态检查路径。
 */
#include "vm_internal.h"

#define VT_UNK 0xFFu

static int g_vok, g_vfail, g_vstats_reg;
static void verify_stats_dump(void) {
    if (getenv("CSG_VERIFY_STATS"))
        fprintf(stderr, "[verify] ok=%d fallback=%d\n", g_vok, g_vfail);
}
static void verify_stats_note(int ok) {
    if (!g_vstats_reg) { g_vstats_reg = 1; atexit(verify_stats_dump); }
    if (ok) g_vok++; else g_vfail++;
}

static uint16_t v_u2(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t v_u4(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int is_cat2(uint8_t t) { return t == VAL_LONG || t == VAL_DOUBLE; }

static int is_cat1_slot(uint8_t t) {
    return t == VAL_INT || t == VAL_FLOAT || t == VAL_REF || t == VAL_NULL;
}

static int v_insn_len(const uint8_t *code, uint32_t len, uint32_t pc) {
    if (pc >= len) return 0;
    uint8_t op = code[pc];
    uint32_t n = 0;
    if (op <= 0x0f) n = 1;
    else if (op == 0x10 || op == 0x12) n = 2;
    else if (op == 0x11 || op == 0x13 || op == 0x14) n = 3;
    else if (op >= 0x15 && op <= 0x19) n = 2;
    else if (op >= 0x1a && op <= 0x35) n = 1;
    else if (op >= 0x36 && op <= 0x3a) n = 2;
    else if (op >= 0x3b && op <= 0x83) n = 1;
    else if (op == 0x84) n = 3;
    else if (op >= 0x85 && op <= 0x98) n = 1;
    else if (op >= 0x99 && op <= 0xa8) n = 3;
    else if (op == 0xa9) n = 2;
    else if (op == 0xaa || op == 0xab) {
        uint32_t pos = pc + 1u;
        uint32_t pad = (4u - (pos % 4u)) % 4u;
        if (pos + pad > len) return 0;
        const uint8_t *base = code + pos + pad;
        if (op == 0xaa) {
            if (pos + pad + 12u > len) return 0;
            int32_t low = (int32_t)v_u4(base + 4u);
            int32_t high = (int32_t)v_u4(base + 8u);
            if (high < low) return 0;
            uint64_t cnt = (uint64_t)((int64_t)high - (int64_t)low + 1);
            if (cnt > 65536u) return 0;
            uint64_t total = 1u + pad + 12u + cnt * 4u;
            if (total > len - pc) return 0;
            return (int)total;
        }
        if (pos + pad + 8u > len) return 0;
        int32_t npairs = (int32_t)v_u4(base + 4u);
        if (npairs < 0 || npairs > 65536) return 0;
        uint64_t total = 1u + pad + 8u + (uint64_t)npairs * 8u;
        if (total > len - pc) return 0;
        return (int)total;
    } else if (op >= 0xac && op <= 0xb1) n = 1;
    else if (op >= 0xb2 && op <= 0xb8) n = 3;
    else if (op == 0xb9 || op == 0xba) n = 5;
    else if (op == 0xbb || op == 0xbd || op == 0xc0 || op == 0xc1 ||
             op == 0xc6 || op == 0xc7) n = 3;
    else if (op == 0xbc) n = 2;
    else if (op == 0xbe || op == 0xbf || op == 0xc2 || op == 0xc3) n = 1;
    else if (op == 0xc4) {
        if (pc + 2u > len) return 0;
        uint8_t wop = code[pc + 1u];
        if (wop == 0x84) n = 6;
        else if ((wop >= 0x15 && wop <= 0x19) || (wop >= 0x36 && wop <= 0x3a)) n = 4;
        else return 0;
    } else if (op == 0xc5) n = 4;
    else if (op == 0xc8 || op == 0xc9) n = 5;
    else return 0;
    if (pc + n > len) return 0;
    return (int)n;
}

static const char *cp_any_desc(const ClassFile *cf, uint16_t idx) {
    if (!cf || !cf->cp || idx == 0 || idx >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[idx];
    if (!(e->tag >= 9 && e->tag <= 11) && e->tag != 17 && e->tag != 18) return NULL;
    uint16_t nat = e->u.ref.name_and_type_index;
    if (nat == 0 || nat >= cf->cp_count) return NULL;
    const CpEntry *n = &cf->cp[nat];
    if (n->tag != 12) return NULL;
    return cf_utf8(cf, n->u.nat.desc_index);
}

/* 解析单个字段描述符，返回 VAL_* 或 -1；*used 为消耗字节数。 */
static int desc_field_kind(const char *d, int *used) {
    if (!d || !*d) return -1;
    const char *p = d;
    if (*p == '[') {
        while (*p == '[') p++;
        if (*p == 'L') {
            p++;
            while (*p && *p != ';') p++;
            if (!*p) return -1;
            p++;
        } else if (*p && strchr("ZBCSIJFD", *p)) {
            p++;
        } else {
            return -1;
        }
        if (used) *used = (int)(p - d);
        return VAL_REF;
    }
    if (*p == 'L') {
        p++;
        while (*p && *p != ';') p++;
        if (!*p) return -1;
        p++;
        if (used) *used = (int)(p - d);
        return VAL_REF;
    }
    int k;
    switch (*p) {
        case 'Z': case 'B': case 'C': case 'S': case 'I': k = VAL_INT; break;
        case 'F': k = VAL_FLOAT; break;
        case 'J': k = VAL_LONG; break;
        case 'D': k = VAL_DOUBLE; break;
        default: return -1;
    }
    if (used) *used = 1;
    return k;
}

/* 解析方法描述符：参数按“值”返回 kind（long/double 也只占一个数组项），
   压栈/弹栈时由 vpush/vpop 处理其两槽宽度。 */
static int desc_parse_method(const char *d, uint8_t *arg_kinds, int maxargs,
                             int *nargs, uint8_t *ret_kind, int *ret_slots) {
    if (!d || *d != '(') return 0;
    const char *p = d + 1;
    int n = 0;
    while (*p && *p != ')') {
        int used = 0;
        int k = desc_field_kind(p, &used);
        if (k < 0 || used <= 0) return 0;
        if (n >= maxargs) return 0;
        arg_kinds[n++] = (uint8_t)k;
        p += used;
    }
    if (*p != ')') return 0;
    p++;
    if (*p == 'V') {
        if (p[1] != 0) return 0;
        if (ret_kind) *ret_kind = VAL_TOP;
        if (ret_slots) *ret_slots = 0;
    } else {
        int used = 0;
        int k = desc_field_kind(p, &used);
        if (k < 0 || p[used] != 0) return 0;
        if (ret_kind) *ret_kind = (uint8_t)k;
        if (ret_slots) *ret_slots = is_cat2((uint8_t)k) ? 2 : 1;
    }
    if (nargs) *nargs = n;
    return 1;
}

typedef struct {
    uint32_t pc;
    uint8_t *locals;
    uint8_t *stack;
    uint16_t sp;
} VFrame;

typedef struct {
    const ClassFile *cf;
    const MethodInfo *m;
    const uint8_t *code;
    uint32_t len;
    uint16_t maxl;
    uint16_t maxs;
    const uint8_t *valid;
    VFrame *frames;
    int nframes;
    uint8_t *entry_locals;
    uint8_t ret_kind;
    int ret_slots;
} Vctx;

static void frames_free(VFrame *f, int n) {
    if (!f) return;
    for (int i = 0; i < n; i++) {
        free(f[i].locals);
        free(f[i].stack);
    }
    free(f);
}

static const VFrame *find_frame(const Vctx *c, uint32_t pc) {
    int lo = 0, hi = c->nframes - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (c->frames[mid].pc == pc) return &c->frames[mid];
        if (c->frames[mid].pc < pc) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static int init_entry_locals(const ClassFile *cf, const MethodInfo *m,
                             uint8_t *locals, uint16_t maxl, int *used_slots) {
    memset(locals, VAL_TOP, maxl ? maxl : 1);
    const char *desc = cf_utf8(cf, m->desc_index);
    uint8_t args[256];
    int nargs = 0;
    if (!desc_parse_method(desc, args, 256, &nargs, NULL, NULL)) return 0;
    int slot = 0;
    if (!(m->access_flags & ACC_STATIC)) {
        if (slot >= (int)maxl) return 0;
        locals[slot++] = VAL_REF;
    }
    for (int i = 0; i < nargs; i++) {
        int w = is_cat2(args[i]) ? 2 : 1;
        if (slot + w > (int)maxl) return 0;
        locals[slot] = args[i];
        if (w == 2) locals[slot + 1] = VAL_TOP;
        slot += w;
    }
    if (used_slots) *used_slots = slot;
    return 1;
}

static int read_vti(const ClassFile *cf, const MethodInfo *m, const uint8_t *sm,
                    uint32_t len, uint32_t *pos, uint8_t *out) {
    if (*pos >= len) return -1;
    uint8_t tag = sm[(*pos)++];
    switch (tag) {
        case 0: out[0] = VAL_TOP; return 1;
        case 1: out[0] = VAL_INT; return 1;
        case 2: out[0] = VAL_FLOAT; return 1;
        case 3: out[0] = VAL_DOUBLE; out[1] = VAL_TOP; return 2;
        case 4: out[0] = VAL_LONG; out[1] = VAL_TOP; return 2;
        case 5: out[0] = VAL_NULL; return 1;
        case 6: out[0] = VAL_REF; return 1;
        case 7: {
            if (*pos + 2u > len) return -1;
            uint16_t ci = v_u2(sm + *pos);
            *pos += 2;
            if (!cf || !cf->cp || ci == 0 || ci >= cf->cp_count || cf->cp[ci].tag != 7) return -1;
            out[0] = VAL_REF;
            return 1;
        }
        case 8: {
            if (*pos + 2u > len) return -1;
            uint16_t off = v_u2(sm + *pos);
            *pos += 2;
            if (!m->code || off >= m->code_len || m->code[off] != 0xbb) return -1;
            out[0] = VAL_REF;
            return 1;
        }
        default: return -1;
    }
}

/* 解析 StackMapTable 成按 pc 升序的帧数组。失败返回 0。 */
static int parse_stackmap_frames(Vctx *c, uint8_t *cur_locals, int cur_slots) {
    const MethodInfo *m = c->m;
    const uint8_t *sm = m->stackmap;
    uint32_t slen = m->stackmap_len;
    if (!sm || slen < 2) return 0;
    uint32_t nent = v_u2(sm);
    uint32_t pos = 2;
    VFrame *frames = NULL;
    int nf = 0, capf = 0;
    uint8_t *loc_tmp = (uint8_t *)malloc(c->maxl ? c->maxl : 1);
    uint8_t *st_tmp = (uint8_t *)malloc(c->maxs ? c->maxs : 1);
    if (!loc_tmp || !st_tmp) goto fail;
    uint32_t prev_pc = 0;
    int first = 1;
    for (uint32_t ei = 0; ei < nent; ei++) {
        if (pos >= slen) goto fail;
        uint8_t ft = sm[pos++];
        uint32_t delta = 0;
        uint32_t sp = 0;
        uint8_t *full_stack = NULL;
        if (ft <= 63) {
            delta = ft;
        } else if (ft <= 127) {
            delta = (uint32_t)(ft - 64);
            int n = read_vti(c->cf, m, sm, slen, &pos, st_tmp);
            if (n < 0 || (uint32_t)n > c->maxs) goto fail;
            sp = (uint32_t)n;
        } else if (ft == 247) {
            if (pos + 2u > slen) goto fail;
            delta = v_u2(sm + pos);
            pos += 2;
            int n = read_vti(c->cf, m, sm, slen, &pos, st_tmp);
            if (n < 0 || (uint32_t)n > c->maxs) goto fail;
            sp = (uint32_t)n;
        } else if (ft >= 248 && ft <= 250) {
            if (pos + 2u > slen) goto fail;
            delta = v_u2(sm + pos);
            pos += 2;
            int k = 251 - (int)ft;
            while (k-- > 0) {
                if (cur_slots <= 0) goto fail;
                if (cur_slots >= 2 && cur_locals[cur_slots - 1] == VAL_TOP &&
                    is_cat2(cur_locals[cur_slots - 2])) cur_slots -= 2;
                else cur_slots -= 1;
            }
        } else if (ft == 251) {
            if (pos + 2u > slen) goto fail;
            delta = v_u2(sm + pos);
            pos += 2;
        } else if (ft >= 252 && ft <= 254) {
            if (pos + 2u > slen) goto fail;
            delta = v_u2(sm + pos);
            pos += 2;
            int k = (int)ft - 251;
            while (k-- > 0) {
                int n = read_vti(c->cf, m, sm, slen, &pos, loc_tmp);
                if (n < 0 || cur_slots + n > (int)c->maxl) goto fail;
                for (int j = 0; j < n; j++) cur_locals[cur_slots + j] = loc_tmp[j];
                cur_slots += n;
            }
        } else if (ft == 255) {
            if (pos + 2u > slen) goto fail;
            delta = v_u2(sm + pos);
            pos += 2;
            if (pos + 2u > slen) goto fail;
            uint32_t nl = v_u2(sm + pos);
            pos += 2;
            memset(cur_locals, VAL_TOP, c->maxl ? c->maxl : 1);
            cur_slots = 0;
            for (uint32_t li = 0; li < nl; li++) {
                int n = read_vti(c->cf, m, sm, slen, &pos, loc_tmp);
                if (n < 0 || cur_slots + n > (int)c->maxl) goto fail;
                for (int j = 0; j < n; j++) cur_locals[cur_slots + j] = loc_tmp[j];
                cur_slots += n;
            }
            if (pos + 2u > slen) goto fail;
            uint32_t ns = v_u2(sm + pos);
            pos += 2;
            sp = 0;
            for (uint32_t si = 0; si < ns; si++) {
                int n = read_vti(c->cf, m, sm, slen, &pos, st_tmp);
                if (n < 0 || sp + (uint32_t)n > (uint32_t)c->maxs) goto fail;
                sp += (uint32_t)n;
            }
            full_stack = st_tmp;
        } else {
            goto fail;
        }
        uint32_t pc = first ? delta : prev_pc + delta + 1u;
        if (pc >= c->len || !c->valid[pc]) goto fail;
        if (!first && pc <= prev_pc) goto fail;
        first = 0;
        prev_pc = pc;
        if (nf >= capf) {
            int nc = capf ? capf * 2 : 16;
            VFrame *nfp = (VFrame *)realloc(frames, (size_t)nc * sizeof(VFrame));
            if (!nfp) goto fail;
            frames = nfp;
            capf = nc;
        }
        VFrame *fr = &frames[nf];
        memset(fr, 0, sizeof(*fr));
        fr->pc = pc;
        fr->locals = (uint8_t *)malloc(c->maxl ? c->maxl : 1);
        fr->stack = (uint8_t *)malloc(sp ? sp : 1);
        if (!fr->locals || !fr->stack) { free(fr->locals); free(fr->stack); goto fail; }
        memset(fr->locals, VAL_TOP, c->maxl ? c->maxl : 1);
        int copy_slots = cur_slots < (int)c->maxl ? cur_slots : (int)c->maxl;
        if (copy_slots > 0) memcpy(fr->locals, cur_locals, (size_t)copy_slots);
        if (sp > 0) memcpy(fr->stack, full_stack ? full_stack : st_tmp, sp);
        /* 栈槽必须是合法值序列，不允许孤立 TOP。 */
        uint16_t ts = 0;
        while (ts < sp) {
            uint8_t t = fr->stack[ts];
            if (t == VAL_TOP) { free(fr->locals); free(fr->stack); goto fail; }
            if (is_cat2(t)) {
                if (ts + 1u >= sp || fr->stack[ts + 1u] != VAL_TOP) {
                    free(fr->locals); free(fr->stack); goto fail;
                }
                ts += 2;
            } else {
                ts += 1;
            }
        }
        /* 声明栈里的 long/double 占两槽，sp 已按槽计；不允许末尾落单。 */
        fr->sp = (uint16_t)sp;
        nf++;
    }
    if (pos != slen) goto fail;
    free(loc_tmp);
    free(st_tmp);
    c->frames = frames;
    c->nframes = nf;
    return 1;
fail:
    free(loc_tmp);
    free(st_tmp);
    frames_free(frames, nf);
    return 0;
}

static int locals_compat(uint8_t cur, uint8_t want) {
    if (want == VAL_TOP) return 1;
    if (cur == want) return 1;
    if ((cur == VAL_REF || cur == VAL_NULL) && (want == VAL_REF || want == VAL_NULL)) return 1;
    return 0;
}

static int stack_compat(uint8_t cur, uint8_t want) {
    if (cur == want) return 1;
    if ((cur == VAL_REF || cur == VAL_NULL) && (want == VAL_REF || want == VAL_NULL)) return 1;
    return 0;
}

static int check_edge(const Vctx *c, uint32_t target, const uint8_t *locals,
                      const uint8_t *st, int sp) {
    if (target >= c->len || !c->valid[target]) return 0;
    if (target == 0) {
        if (sp != 0) return 0;
        for (int i = 0; i < (int)c->maxl; i++) {
            if (!locals_compat(locals[i], c->entry_locals[i])) return 0;
        }
        return 1;
    }
    const VFrame *vf = find_frame(c, target);
    if (!vf) return 0;
    if (sp != (int)vf->sp) return 0;
    for (int i = 0; i < sp; i++) {
        if (!stack_compat(st[i], vf->stack[i])) return 0;
    }
    for (int i = 0; i < (int)c->maxl; i++) {
        if (!locals_compat(locals[i], vf->locals[i])) return 0;
    }
    return 1;
}

static int vpush(uint8_t *st, int *sp, int cap, uint8_t kind) {
    int n = is_cat2(kind) ? 2 : 1;
    if (*sp + n > cap) return 0;
    st[(*sp)++] = kind;
    if (n == 2) st[(*sp)++] = VAL_TOP;
    return 1;
}

static int vpop(uint8_t *st, int *sp, uint8_t want) {
    if (is_cat2(want)) {
        if (*sp < 2 || st[*sp - 1] != VAL_TOP || st[*sp - 2] != want) return 0;
        *sp -= 2;
        return 1;
    }
    if (*sp < 1) return 0;
    uint8_t t = st[*sp - 1];
    if (want == VAL_REF) {
        if (t != VAL_REF && t != VAL_NULL) return 0;
        (*sp)--;
        return 1;
    }
    if (t != want) return 0;
    (*sp)--;
    return 1;
}

/* 栈顶的 n 个槽是否构成一个合法的“值组”：n=1 为一个 cat1，n=2 为一个 cat2 或两个 cat1。 */
static int slot_group_valid(const uint8_t *st, int sp, int n) {
    if (n == 1) return sp >= 1 && is_cat1_slot(st[sp - 1]);
    if (n == 2) {
        if (sp < 2) return 0;
        if (st[sp - 1] == VAL_TOP) return is_cat2(st[sp - 2]);
        return is_cat1_slot(st[sp - 1]) && is_cat1_slot(st[sp - 2]);
    }
    return 0;
}

/* dup / dup_x1 / dup_x2 / dup2 / dup2_x1 / dup2_x2 的统一槽位操作：
   top_len=1/2 为复制槽位数（dup2 组固定 2 槽），skip_len=0/1/2 为插入位置下方跳过的槽数。 */
static int stack_dup_family(uint8_t *st, int *sp, int cap, int top_len, int skip_len) {
    if (!slot_group_valid(st, *sp, top_len)) return 0;
    if (skip_len > 0 && !slot_group_valid(st, *sp - top_len, skip_len)) return 0;
    if (*sp + top_len > cap) return 0;
    int prefix = *sp - top_len - skip_len;
    uint8_t tmp[2];
    memcpy(tmp, st + prefix + skip_len, (size_t)top_len);
    if (skip_len > 0) {
        memmove(st + prefix + top_len, st + prefix, (size_t)skip_len);
    }
    memcpy(st + prefix, tmp, (size_t)top_len);
    memcpy(st + prefix + top_len + skip_len, tmp, (size_t)top_len);
    *sp += top_len;
    return 1;
}

static int local_get_ok(const uint8_t *locals, int maxl, int slot, uint8_t want) {
    if (slot < 0 || slot >= maxl) return 0;
    if (is_cat2(want)) {
        return slot + 1 < maxl && locals[slot] == want && locals[slot + 1] == VAL_TOP;
    }
    uint8_t t = locals[slot];
    if (want == VAL_REF) return t == VAL_REF || t == VAL_NULL;
    return t == want;
}

static int local_store(uint8_t *locals, int maxl, int slot, uint8_t kind) {
    if (slot < 0 || slot >= maxl) return 0;
    if (is_cat2(kind)) {
        if (slot + 1 >= maxl) return 0;
        locals[slot] = kind;
        locals[slot + 1] = VAL_TOP;
    } else {
        locals[slot] = kind;
    }
    return 1;
}

static int ldc_push(const ClassFile *cf, uint16_t idx, int wide,
                    uint8_t *st, int *sp, int cap) {
    if (!cf || !cf->cp || idx == 0 || idx >= cf->cp_count) return 0;
    const CpEntry *e = &cf->cp[idx];
    uint8_t kind;
    switch (e->tag) {
        case 3: kind = VAL_INT; break;
        case 4: kind = VAL_FLOAT; break;
        case 5:
            if (!wide) return 0;
            kind = VAL_LONG;
            break;
        case 6:
            if (!wide) return 0;
            kind = VAL_DOUBLE;
            break;
        case 7: case 8: case 15: case 16: kind = VAL_REF; break;
        case 17: {
            const char *d = cp_any_desc(cf, idx);
            int used = 0;
            int k = desc_field_kind(d, &used);
            if (k < 0 || !d || d[used] != 0) return 0;
            kind = (uint8_t)k;
            break;
        }
        default: return 0;
    }
    return vpush(st, sp, cap, kind);
}

static int field_ref_kind(const ClassFile *cf, uint16_t idx, uint8_t *kind) {
    if (!cf || !cf->cp || idx == 0 || idx >= cf->cp_count) return 0;
    if (cf->cp[idx].tag != 9) return 0;
    const char *d = cp_any_desc(cf, idx);
    int used = 0;
    int k = desc_field_kind(d, &used);
    if (k < 0 || !d || d[used]) return 0;
    *kind = (uint8_t)k;
    return 1;
}

static int class_cp_ok(const ClassFile *cf, uint16_t idx) {
    return cf && cf->cp && idx != 0 && idx < cf->cp_count && cf->cp[idx].tag == 7;
}

static int do_load(Vctx *ctx, uint8_t kind, int slot, uint8_t *locals,
                   uint8_t *st, int *sp) {
    if (!local_get_ok(locals, ctx->maxl, slot, kind)) return 0;
    return vpush(st, sp, ctx->maxs, kind);
}

static int do_store(Vctx *ctx, uint8_t kind, int slot, uint8_t *locals,
                    uint8_t *st, int *sp) {
    if (!vpop(st, sp, kind)) return 0;
    if (slot < 0 || slot >= (int)ctx->maxl) return 0;
    if (kind == VAL_REF) return local_store(locals, ctx->maxl, slot, VAL_REF);
    return local_store(locals, ctx->maxl, slot, kind);
}

static int verify_step(Vctx *c, uint32_t pc, uint32_t ilen, uint8_t *locals,
                       uint8_t *st, int *sp) {
    const uint8_t *code = c->code;
    uint8_t op = code[pc];
    const ClassFile *cf = c->cf;
    int maxl = c->maxl;
    int cap = c->maxs;
    (void)ilen;

#define VPOP(k) do { if (!vpop(st, sp, (uint8_t)(k))) return 0; } while (0)
#define VPUSH(k) do { if (!vpush(st, sp, cap, (uint8_t)(k))) return 0; } while (0)

    switch (op) {
        case 0x00: return 1;
        case 0x01: VPUSH(VAL_NULL); return 1;
        case 0x02: case 0x03: case 0x04: case 0x05:
        case 0x06: case 0x07: case 0x08: VPUSH(VAL_INT); return 1;
        case 0x09: case 0x0a: VPUSH(VAL_LONG); return 1;
        case 0x0b: case 0x0c: case 0x0d: VPUSH(VAL_FLOAT); return 1;
        case 0x0e: case 0x0f: VPUSH(VAL_DOUBLE); return 1;
        case 0x10: case 0x11: VPUSH(VAL_INT); return 1;
        case 0x12: return ldc_push(cf, code[pc + 1u], 0, st, sp, cap);
        case 0x13: return ldc_push(cf, v_u2(code + pc + 1u), 0, st, sp, cap);
        case 0x14: return ldc_push(cf, v_u2(code + pc + 1u), 1, st, sp, cap);

        case 0x15: case 0x1a: case 0x1b: case 0x1c: case 0x1d: {
            int slot = (op == 0x15u) ? code[pc + 1u] : (int)op - 0x1a;
            return do_load(c, VAL_INT, slot, locals, st, sp);
        }
        case 0x16: case 0x1e: case 0x1f: case 0x20: case 0x21: {
            int slot = (op == 0x16u) ? code[pc + 1u] : (int)op - 0x1e;
            return do_load(c, VAL_LONG, slot, locals, st, sp);
        }
        case 0x17: case 0x22: case 0x23: case 0x24: case 0x25: {
            int slot = (op == 0x17u) ? code[pc + 1u] : (int)op - 0x22;
            return do_load(c, VAL_FLOAT, slot, locals, st, sp);
        }
        case 0x18: case 0x26: case 0x27: case 0x28: case 0x29: {
            int slot = (op == 0x18u) ? code[pc + 1u] : (int)op - 0x26;
            return do_load(c, VAL_DOUBLE, slot, locals, st, sp);
        }
        case 0x19: case 0x2a: case 0x2b: case 0x2c: case 0x2d: {
            int slot = (op == 0x19u) ? code[pc + 1u] : (int)op - 0x2a;
            return do_load(c, VAL_REF, slot, locals, st, sp);
        }
        case 0x2e: case 0x2f: case 0x30: case 0x31: case 0x32:
        case 0x33: case 0x34: case 0x35: {
            static const uint8_t rk[8] = {
                VAL_INT, VAL_LONG, VAL_FLOAT, VAL_DOUBLE,
                VAL_REF, VAL_INT, VAL_INT, VAL_INT
            };
            VPOP(VAL_INT);
            VPOP(VAL_REF);
            VPUSH(rk[op - 0x2eu]);
            return 1;
        }
        case 0x36: case 0x3b: case 0x3c: case 0x3d: case 0x3e: {
            int slot = (op == 0x36u) ? code[pc + 1u] : (int)op - 0x3b;
            return do_store(c, VAL_INT, slot, locals, st, sp);
        }
        case 0x37: case 0x3f: case 0x40: case 0x41: case 0x42: {
            int slot = (op == 0x37u) ? code[pc + 1u] : (int)op - 0x3f;
            return do_store(c, VAL_LONG, slot, locals, st, sp);
        }
        case 0x38: case 0x43: case 0x44: case 0x45: case 0x46: {
            int slot = (op == 0x38u) ? code[pc + 1u] : (int)op - 0x43;
            return do_store(c, VAL_FLOAT, slot, locals, st, sp);
        }
        case 0x39: case 0x47: case 0x48: case 0x49: case 0x4a: {
            int slot = (op == 0x39u) ? code[pc + 1u] : (int)op - 0x47;
            return do_store(c, VAL_DOUBLE, slot, locals, st, sp);
        }
        case 0x3a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: {
            int slot = (op == 0x3au) ? code[pc + 1u] : (int)op - 0x4b;
            return do_store(c, VAL_REF, slot, locals, st, sp);
        }
        case 0x4f: case 0x50: case 0x51: case 0x52: case 0x53:
        case 0x54: case 0x55: case 0x56: {
            static const uint8_t vk[8] = {
                VAL_INT, VAL_LONG, VAL_FLOAT, VAL_DOUBLE,
                VAL_REF, VAL_INT, VAL_INT, VAL_INT
            };
            VPOP(vk[op - 0x4fu]);
            VPOP(VAL_INT);
            VPOP(VAL_REF);
            return 1;
        }
        case 0x57:
            if (!slot_group_valid(st, *sp, 1)) return 0;
            (*sp)--;
            return 1;
        case 0x58:
            if (!slot_group_valid(st, *sp, 2)) return 0;
            *sp -= 2;
            return 1;
        case 0x59: return stack_dup_family(st, sp, cap, 1, 0);
        case 0x5a: return stack_dup_family(st, sp, cap, 1, 1);
        case 0x5b: return stack_dup_family(st, sp, cap, 1, 2);
        case 0x5c: return stack_dup_family(st, sp, cap, 2, 0);
        case 0x5d: return stack_dup_family(st, sp, cap, 2, 1);
        case 0x5e: return stack_dup_family(st, sp, cap, 2, 2);
        case 0x5f: {
            if (*sp < 2 || !is_cat1_slot(st[*sp - 1]) || !is_cat1_slot(st[*sp - 2])) return 0;
            uint8_t t = st[*sp - 1];
            st[*sp - 1] = st[*sp - 2];
            st[*sp - 2] = t;
            return 1;
        }
        /* int 二元 */
        case 0x60: case 0x64: case 0x68: case 0x6c: case 0x70:
        case 0x7e: case 0x80: case 0x82:
            VPOP(VAL_INT); VPOP(VAL_INT); VPUSH(VAL_INT); return 1;
        /* long 二元 */
        case 0x61: case 0x65: case 0x69: case 0x6d: case 0x71:
        case 0x7f: case 0x81: case 0x83:
            VPOP(VAL_LONG); VPOP(VAL_LONG); VPUSH(VAL_LONG); return 1;
        /* float 二元 */
        case 0x62: case 0x66: case 0x6a: case 0x6e:
            VPOP(VAL_FLOAT); VPOP(VAL_FLOAT); VPUSH(VAL_FLOAT); return 1;
        /* double 二元 */
        case 0x63: case 0x67: case 0x6b: case 0x6f:
            VPOP(VAL_DOUBLE); VPOP(VAL_DOUBLE); VPUSH(VAL_DOUBLE); return 1;
        /* int 移位 */
        case 0x78: case 0x7a: case 0x7c:
            VPOP(VAL_INT); VPOP(VAL_INT); VPUSH(VAL_INT); return 1;
        /* long 移位 */
        case 0x79: case 0x7b: case 0x7d:
            VPOP(VAL_INT); VPOP(VAL_LONG); VPUSH(VAL_LONG); return 1;
        /* 取负 */
        case 0x74: VPOP(VAL_INT); VPUSH(VAL_INT); return 1;
        case 0x75: VPOP(VAL_LONG); VPUSH(VAL_LONG); return 1;
        case 0x76: VPOP(VAL_FLOAT); VPUSH(VAL_FLOAT); return 1;
        case 0x77: VPOP(VAL_DOUBLE); VPUSH(VAL_DOUBLE); return 1;
        case 0x84: {
            int slot = code[pc + 1u];
            if (slot >= maxl || locals[slot] != VAL_INT) return 0;
            return 1;
        }
        /* 转换 */
        case 0x85: VPOP(VAL_INT); VPUSH(VAL_LONG); return 1;
        case 0x86: VPOP(VAL_INT); VPUSH(VAL_FLOAT); return 1;
        case 0x87: VPOP(VAL_INT); VPUSH(VAL_DOUBLE); return 1;
        case 0x88: VPOP(VAL_LONG); VPUSH(VAL_INT); return 1;
        case 0x89: VPOP(VAL_LONG); VPUSH(VAL_FLOAT); return 1;
        case 0x8a: VPOP(VAL_LONG); VPUSH(VAL_DOUBLE); return 1;
        case 0x8b: VPOP(VAL_FLOAT); VPUSH(VAL_INT); return 1;
        case 0x8c: VPOP(VAL_FLOAT); VPUSH(VAL_LONG); return 1;
        case 0x8d: VPOP(VAL_FLOAT); VPUSH(VAL_DOUBLE); return 1;
        case 0x8e: VPOP(VAL_DOUBLE); VPUSH(VAL_INT); return 1;
        case 0x8f: VPOP(VAL_DOUBLE); VPUSH(VAL_LONG); return 1;
        case 0x90: VPOP(VAL_DOUBLE); VPUSH(VAL_FLOAT); return 1;
        case 0x91: case 0x92: case 0x93: VPOP(VAL_INT); VPUSH(VAL_INT); return 1;
        /* 比较 */
        case 0x94: VPOP(VAL_LONG); VPOP(VAL_LONG); VPUSH(VAL_INT); return 1;
        case 0x95: case 0x96: VPOP(VAL_FLOAT); VPOP(VAL_FLOAT); VPUSH(VAL_INT); return 1;
        case 0x97: case 0x98: VPOP(VAL_DOUBLE); VPOP(VAL_DOUBLE); VPUSH(VAL_INT); return 1;
        /* 条件分支 */
        case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: {
            VPOP(VAL_INT);
            int32_t t = (int32_t)pc + (int16_t)v_u2(code + pc + 1u);
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            return 1;
        }
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: {
            VPOP(VAL_INT); VPOP(VAL_INT);
            int32_t t = (int32_t)pc + (int16_t)v_u2(code + pc + 1u);
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            return 1;
        }
        case 0xa5: case 0xa6: {
            VPOP(VAL_REF); VPOP(VAL_REF);
            int32_t t = (int32_t)pc + (int16_t)v_u2(code + pc + 1u);
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            return 1;
        }
        case 0xa7: {
            int32_t t = (int32_t)pc + (int16_t)v_u2(code + pc + 1u);
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            return 2;
        }
        case 0xa8: case 0xa9: case 0xc9: return 0;
        case 0xaa: {
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            const uint8_t *base = code + pc + 1u + pad;
            int32_t dflt = (int32_t)v_u4(base);
            int32_t low = (int32_t)v_u4(base + 4u);
            int32_t high = (int32_t)v_u4(base + 8u);
            if (high < low) return 0;
            VPOP(VAL_INT);
            int32_t t = (int32_t)pc + dflt;
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            uint64_t cnt = (uint64_t)((int64_t)high - (int64_t)low + 1);
            if (cnt > 65536u) return 0;
            for (uint64_t k = 0; k < cnt; k++) {
                int32_t off = (int32_t)v_u4(base + 12u + (uint32_t)k * 4u);
                t = (int32_t)pc + off;
                if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            }
            return 2;
        }
        case 0xab: {
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            const uint8_t *base = code + pc + 1u + pad;
            int32_t dflt = (int32_t)v_u4(base);
            int32_t npairs = (int32_t)v_u4(base + 4u);
            if (npairs < 0 || npairs > 65536) return 0;
            VPOP(VAL_INT);
            int32_t t = (int32_t)pc + dflt;
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            for (int32_t k = 0; k < npairs; k++) {
                int32_t off = (int32_t)v_u4(base + 12u + (uint32_t)k * 8u);
                t = (int32_t)pc + off;
                if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            }
            return 2;
        }
        case 0xc6: case 0xc7: {
            VPOP(VAL_REF);
            int32_t t = (int32_t)pc + (int16_t)v_u2(code + pc + 1u);
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            return 1;
        }
        case 0xc8: {
            int32_t t = (int32_t)((int64_t)pc + (int64_t)(int32_t)v_u4(code + pc + 1u));
            if (t < 0 || !check_edge(c, (uint32_t)t, locals, st, *sp)) return 0;
            return 2;
        }
        /* 返回 */
        case 0xac: case 0xad: case 0xae: case 0xaf: case 0xb0: {
            uint8_t want = (op == 0xacu) ? VAL_INT : (op == 0xadu) ? VAL_LONG
                         : (op == 0xaeu) ? VAL_FLOAT : (op == 0xafu) ? VAL_DOUBLE : VAL_REF;
            if (c->ret_slots == 0 || c->ret_kind != want) return 0;
            VPOP(want);
            return *sp == 0 ? 2 : 0;
        }
        case 0xb1:
            if (c->ret_slots != 0) return 0;
            return *sp == 0 ? 2 : 0;
        /* 字段 */
        case 0xb2: case 0xb3: case 0xb4: case 0xb5: {
            uint16_t idx = v_u2(code + pc + 1u);
            uint8_t fk = 0;
            if (!field_ref_kind(cf, idx, &fk)) return 0;
            if (op == 0xb2u) { VPUSH(fk); return 1; }
            if (op == 0xb3u) { VPOP(fk); return 1; }
            if (op == 0xb4u) { VPOP(VAL_REF); VPUSH(fk); return 1; }
            VPOP(fk); VPOP(VAL_REF); return 1;
        }
        /* 调用 */
        case 0xb6: case 0xb7: case 0xb8: case 0xb9: case 0xba: {
            uint16_t idx = v_u2(code + pc + 1u);
            const char *desc = cp_any_desc(cf, idx);
            uint8_t args[256];
            int nargs = 0;
            uint8_t rk = VAL_TOP;
            int rs = 0;
            if (!desc_parse_method(desc, args, 256, &nargs, &rk, &rs)) return 0;
            for (int i = nargs - 1; i >= 0; i--) VPOP(args[i]);
            if (op != 0xb8u && op != 0xbau) VPOP(VAL_REF);
            if (rs > 0) VPUSH(rk);
            return 1;
        }
        case 0xbb: {
            uint16_t idx = v_u2(code + pc + 1u);
            if (!class_cp_ok(cf, idx)) return 0;
            VPUSH(VAL_REF);
            return 1;
        }
        case 0xbc: {
            uint8_t at = code[pc + 1u];
            if (at < 4 || at > 11) return 0;
            VPOP(VAL_INT);
            VPUSH(VAL_REF);
            return 1;
        }
        case 0xbd: {
            uint16_t idx = v_u2(code + pc + 1u);
            if (!class_cp_ok(cf, idx)) return 0;
            VPOP(VAL_INT);
            VPUSH(VAL_REF);
            return 1;
        }
        case 0xbe: VPOP(VAL_REF); VPUSH(VAL_INT); return 1;
        case 0xbf: VPOP(VAL_REF); return *sp == 0 ? 2 : 0;
        case 0xc0: {
            uint16_t idx = v_u2(code + pc + 1u);
            if (!class_cp_ok(cf, idx)) return 0;
            VPOP(VAL_REF);
            VPUSH(VAL_REF);
            return 1;
        }
        case 0xc1: {
            uint16_t idx = v_u2(code + pc + 1u);
            if (!class_cp_ok(cf, idx)) return 0;
            VPOP(VAL_REF);
            VPUSH(VAL_INT);
            return 1;
        }
        case 0xc2: case 0xc3:
            VPOP(VAL_REF);
            return 1;
        case 0xc4: {
            uint8_t wop = code[pc + 1u];
            int slot = v_u2(code + pc + 2u);
            if (slot >= maxl) return 0;
            switch (wop) {
                case 0x15: return do_load(c, VAL_INT, slot, locals, st, sp);
                case 0x16: return do_load(c, VAL_LONG, slot, locals, st, sp);
                case 0x17: return do_load(c, VAL_FLOAT, slot, locals, st, sp);
                case 0x18: return do_load(c, VAL_DOUBLE, slot, locals, st, sp);
                case 0x19: return do_load(c, VAL_REF, slot, locals, st, sp);
                case 0x36: return do_store(c, VAL_INT, slot, locals, st, sp);
                case 0x37: return do_store(c, VAL_LONG, slot, locals, st, sp);
                case 0x38: return do_store(c, VAL_FLOAT, slot, locals, st, sp);
                case 0x39: return do_store(c, VAL_DOUBLE, slot, locals, st, sp);
                case 0x3a: return do_store(c, VAL_REF, slot, locals, st, sp);
                case 0x84:
                    if (slot >= maxl || locals[slot] != VAL_INT) return 0;
                    return 1;
                default: return 0;
            }
        }
        case 0xc5: {
            uint16_t idx = v_u2(code + pc + 1u);
            int dims = code[pc + 3u];
            if (!class_cp_ok(cf, idx) || dims <= 0) return 0;
            for (int i = 0; i < dims; i++) VPOP(VAL_INT);
            VPUSH(VAL_REF);
            return 1;
        }
        default:
            return 0;
    }
#undef VPOP
#undef VPUSH
}

static int g_vfail_line;
static uint32_t g_vfail_pc;
#define VERIFY_FAIL() do { g_vfail_line = __LINE__; goto done; } while (0)

static int simulate_block(Vctx *c, uint32_t start_pc, const uint8_t *init_locals,
                          const uint8_t *init_stack, int init_sp, uint8_t *covered,
                          VmTypeMap *tm) {
    uint8_t *locals = (uint8_t *)malloc(c->maxl ? c->maxl : 1);
    uint8_t *st = (uint8_t *)malloc(c->maxs ? c->maxs : 1);
    if (!locals || !st) { free(locals); free(st); return 0; }
    memcpy(locals, init_locals, c->maxl ? c->maxl : 1);
    if (init_sp > 0) memcpy(st, init_stack, (size_t)init_sp);
    int sp = init_sp;
    uint32_t pc = start_pc;
    int ok = 0;
    for (;;) {
        g_vfail_pc = pc;
        if (pc >= c->len || !c->valid[pc]) VERIFY_FAIL();
        if (covered[pc]) VERIFY_FAIL();
        covered[pc] = 1;
        if (tm) {
            if (c->maxl) memcpy(tm->ltypes + (size_t)pc * c->maxl, locals, c->maxl);
            if (sp > 0) memcpy(tm->stypes + (size_t)pc * c->maxs, st, (size_t)sp);
            tm->sdepth[pc] = (int16_t)sp;
        }
        int ilen = v_insn_len(c->code, c->len, pc);
        if (ilen <= 0) VERIFY_FAIL();
        int ctrl = verify_step(c, pc, (uint32_t)ilen, locals, st, &sp);
        if (!ctrl) VERIFY_FAIL();
        if (sp < 0 || sp > (int)c->maxs) VERIFY_FAIL();
        if (ctrl == 2) { ok = 1; break; }
        uint32_t next = pc + (uint32_t)ilen;
        if (next >= c->len) VERIFY_FAIL();
        if (find_frame(c, next)) {
            if (!check_edge(c, next, locals, st, sp)) VERIFY_FAIL();
            ok = 1;
            break;
        }
        pc = next;
    }
done:
    free(locals);
    free(st);
    return ok;
}

static int verify_internal(const ClassFile *cf, const MethodInfo *m, VmTypeMap *tm) {
    if (!cf || !m || !m->code || m->code_len == 0 || m->code_len > 65535u) return 0;
    if (m->access_flags & (ACC_NATIVE | ACC_ABSTRACT)) return 0;
    if (m->max_stack > 32767u || m->max_locals > 32767u) return 0;
    uint32_t len = m->code_len;
    uint16_t maxl = m->max_locals;
    uint16_t maxs = m->max_stack;
    uint8_t *valid = (uint8_t *)calloc(len, 1);
    uint8_t *covered = (uint8_t *)calloc(len, 1);
    uint8_t *entry_locals = (uint8_t *)malloc(maxl ? maxl : 1);
    uint8_t *cur_locals = NULL;
    Vctx c;
    memset(&c, 0, sizeof(c));
    int ok = 0;
    if (!valid || !covered || !entry_locals) VERIFY_FAIL();
    int entry_slots = 0;
    if (!init_entry_locals(cf, m, entry_locals, maxl, &entry_slots)) VERIFY_FAIL();
    const char *mdesc = cf_utf8(cf, m->desc_index);
    {
        uint8_t tmp_args[256];
        int tna = 0;
        if (!desc_parse_method(mdesc, tmp_args, 256, &tna, &c.ret_kind, &c.ret_slots)) VERIFY_FAIL();
    }
    int has_branch_or_handler = m->exception_count > 0;
    for (uint32_t pc = 0; pc < len; ) {
        int ilen = v_insn_len(m->code, len, pc);
        if (ilen <= 0) VERIFY_FAIL();
        valid[pc] = 1;
        uint8_t op = m->code[pc];
        if ((op >= 0x99 && op <= 0xab) || op == 0xc6 || op == 0xc7 || op == 0xc8) {
            if (op != 0xa8 && op != 0xa9 && op != 0xc9) has_branch_or_handler = 1;
        }
        if (op == 0xa8 || op == 0xa9 || op == 0xc9) VERIFY_FAIL(); /* 遗产子程序交回退 */
        pc += (uint32_t)ilen;
    }
    if (m->stackmap_len > 0) {
        if (cf->major < 50) VERIFY_FAIL();
    } else if (has_branch_or_handler || cf->major < 50) {
        VERIFY_FAIL(); /* 无帧且存在分支/异常处理器：回退动态检查 */
    }
    c.cf = cf;
    c.m = m;
    c.code = m->code;
    c.len = len;
    c.maxl = maxl;
    c.maxs = maxs;
    c.valid = valid;
    c.entry_locals = entry_locals;

    if (m->stackmap_len > 0) {
        cur_locals = (uint8_t *)malloc(maxl ? maxl : 1);
        if (!cur_locals) VERIFY_FAIL();
        memcpy(cur_locals, entry_locals, maxl ? maxl : 1);
        if (!parse_stackmap_frames(&c, cur_locals, entry_slots)) VERIFY_FAIL();
    }

    /* 方法入口若有显式帧，必须与描述符推导的入口状态兼容。 */
    const VFrame *f0 = find_frame(&c, 0);
    if (f0) {
        if (f0->sp != 0) VERIFY_FAIL();
        for (int i = 0; i < (int)maxl; i++) {
            if (!locals_compat(entry_locals[i], f0->locals[i])) VERIFY_FAIL();
        }
    }
    for (uint16_t ei = 0; ei < m->exception_count; ei++) {
        uint32_t hp = m->exceptions[ei].handler_pc;
        if (hp >= len || !valid[hp]) VERIFY_FAIL();
        const VFrame *hf = find_frame(&c, hp);
        if (!hf || hf->sp != 1 || hf->stack[0] != VAL_REF) VERIFY_FAIL();
    }
    if (tm) {
        memset(tm, 0, sizeof(*tm));
        if ((uint64_t)len * ((uint64_t)maxl + (uint64_t)maxs) > 32ULL * 1024 * 1024) VERIFY_FAIL();
        tm->len = len;
        tm->max_locals = maxl;
        tm->max_stack = maxs;
        tm->ltypes = (uint8_t *)malloc((size_t)len * (maxl ? maxl : 1));
        tm->stypes = (uint8_t *)malloc((size_t)len * (maxs ? maxs : 1));
        tm->sdepth = (int16_t *)malloc((size_t)len * sizeof(int16_t));
        if (!tm->ltypes || !tm->stypes || !tm->sdepth) VERIFY_FAIL();
        memset(tm->ltypes, VT_UNK, (size_t)len * (maxl ? maxl : 1));
        memset(tm->stypes, VT_UNK, (size_t)len * (maxs ? maxs : 1));
        memset(tm->sdepth, 0xFF, (size_t)len * sizeof(int16_t));
    }
    /* 先验证 entry 块；再逐个验证所有 StackMapTable 基本块。 */
    if (!simulate_block(&c, 0, entry_locals, NULL, 0, covered, tm)) goto done;
    for (int fi = 0; fi < c.nframes; fi++) {
        if (c.frames[fi].pc == 0) continue;
        if (!simulate_block(&c, c.frames[fi].pc, c.frames[fi].locals,
                            c.frames[fi].stack, c.frames[fi].sp, covered, tm)) goto done;
    }
    for (uint32_t pc = 0; pc < len; pc++) {
        if (valid[pc] && !covered[pc]) VERIFY_FAIL();
    }
    ok = 1;
done:
    if (!ok && getenv("CSG_VERIFY_DBG")) {
        static int s_prints = 0;
        if (s_prints++ < 40) {
            const char *mn = cf_utf8(cf, m->name_index);
            const char *md = cf_utf8(cf, m->desc_index);
            uint8_t fop = (g_vfail_pc < len) ? m->code[g_vfail_pc] : 0;
            fprintf(stderr, "[verify-fail] %s%s line=%d pc=%u op=0x%02x tm=%d\n",
                    mn ? mn : "?", md ? md : "?", g_vfail_line, g_vfail_pc, fop, tm ? 1 : 0);
        }
    }
    free(cur_locals);
    free(valid);
    free(covered);
    free(entry_locals);
    frames_free(c.frames, c.nframes);
    if (!ok && tm) vm_typemap_free(tm);
    return ok;
}

void vm_typemap_free(VmTypeMap *tm) {
    if (!tm) return;
    free(tm->ltypes);
    free(tm->stypes);
    free(tm->sdepth);
    memset(tm, 0, sizeof(*tm));
}

int vm_verify_ensure(LoadedClass *owner, MethodInfo *m) {
    if (!owner || !m) return 0;
    if (m->verify_state) return m->verify_state > 0;
    int ok = verify_internal(&owner->cf, m, NULL);
    verify_stats_note(ok);
    m->verify_state = ok ? 1 : -1;
    return ok;
}

int vm_verify_collect(LoadedClass *owner, MethodInfo *m, VmTypeMap *out) {
    if (!owner || !m || !out) return 0;
    memset(out, 0, sizeof(*out));
    if (m->verify_state < 0) return 0;
    int ok = verify_internal(&owner->cf, m, out);
    verify_stats_note(ok);
    if (ok) {
        m->verify_state = 1;
    } else if (m->verify_state == 0) {
        m->verify_state = -1;
    }
    return ok;
}