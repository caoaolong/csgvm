#include "stackmap.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VT_TOP 0
#define VT_INT 1
#define VT_FLOAT 2
#define VT_DOUBLE 3
#define VT_LONG 4
#define VT_NULL 5
#define VT_UNINIT_THIS 6
#define VT_OBJECT 7
#define VT_UNINIT 8

#define MAX_STACK 256
#define MAX_LOCALS 256

typedef struct {
    uint8_t tag;       /* VT_* */
    uint16_t cp_index; /* VT_OBJECT / VT_UNINIT 的类符号 */
    uint16_t new_pc;   /* VT_UNINIT 对应的 NEW 指令偏移 */
} VType;

typedef struct {
    VType locals[MAX_LOCALS];
    VType stack[MAX_STACK];
    int sp;
    uint16_t max_locals;
} Frame;

typedef struct {
    uint32_t pc;
    Frame frame;
    int set;
} TargetFrame;

static VType vt_top(void) {
    VType t;
    t.tag = VT_TOP;
    t.cp_index = 0;
    t.new_pc = 0;
    return t;
}

static VType vt_int(void) {
    VType t;
    t.tag = VT_INT;
    t.cp_index = 0;
    t.new_pc = 0;
    return t;
}

static VType vt_long(void) {
    VType t;
    t.tag = VT_LONG;
    t.cp_index = 0;
    t.new_pc = 0;
    return t;
}

static VType vt_float(void) {
    VType t;
    t.tag = VT_FLOAT;
    t.cp_index = 0;
    t.new_pc = 0;
    return t;
}

static VType vt_double(void) {
    VType t;
    t.tag = VT_DOUBLE;
    t.cp_index = 0;
    t.new_pc = 0;
    return t;
}

static VType vt_obj(uint16_t cp) {
    VType t;
    t.tag = VT_OBJECT;
    t.cp_index = cp;
    t.new_pc = 0;
    return t;
}

static VType vt_uninitialized(uint16_t class_cp, uint32_t new_pc) {
    VType t;
    t.tag = VT_UNINIT;
    t.cp_index = class_cp;
    t.new_pc = (uint16_t)new_pc;
    return t;
}

static VType vt_uninitialized_this(uint16_t class_cp) {
    VType t;
    t.tag = VT_UNINIT_THIS;
    t.cp_index = class_cp;
    t.new_pc = 0;
    return t;
}

static int vt_is_uninitialized(VType t) {
    return t.tag == VT_UNINIT || t.tag == VT_UNINIT_THIS;
}

static int vt_same_uninitialized(VType a, VType b) {
    if (a.tag != b.tag) return 0;
    if (a.tag == VT_UNINIT_THIS) return 1;
    if (a.tag == VT_UNINIT) return a.new_pc == b.new_pc;
    return 0;
}

static int vt_equal(VType a, VType b) {
    if (a.tag != b.tag) {
        /* null 可与 object 在合并时放宽；equal 检查时 null != object */
        return 0;
    }
    if (a.tag == VT_OBJECT) return a.cp_index == b.cp_index;
    if (a.tag == VT_UNINIT) return a.new_pc == b.new_pc;
    return 1;
}

static const char *cp_class_name(SmtCp *cp, uint16_t class_cp) {
    if (!cp || class_cp == 0 || cp->get_tag(cp, class_cp) != 7) return NULL;
    return cp->get_utf8(cp, cp->get_a(cp, class_cp));
}

static const char *object_class_name(SmtCp *cp, VType t) {
    if (!cp || t.tag != VT_OBJECT || t.cp_index == 0) return NULL;
    return cp_class_name(cp, t.cp_index);
}

static int vt_merge(SmtCp *cp, VType *dst, VType src) {
    if (vt_equal(*dst, src)) return 0;
    /* TOP 与任意类型合并为 TOP（作用域结束后槽位在汇合点常见） */
    if (dst->tag == VT_TOP || src.tag == VT_TOP) {
        if (dst->tag != VT_TOP) {
            *dst = vt_top();
            return 1;
        }
        return 0;
    }
    if (dst->tag == VT_NULL && src.tag == VT_OBJECT) {
        *dst = src;
        return 1;
    }
    if (src.tag == VT_NULL && dst->tag == VT_OBJECT) return 0;

    if (dst->tag == VT_OBJECT && src.tag == VT_OBJECT) {
        const char *left = object_class_name(cp, *dst);
        const char *right = object_class_name(cp, src);
        char common[512];
        const char *common_name = "java/lang/Object";

        if (left && right && cp->common_reference &&
            cp->common_reference(cp, left, right, common, sizeof(common)) == 0 &&
            common[0]) {
            common_name = common;
        }

        uint16_t common_cp = cp->ensure_class(cp, common_name);
        if (common_cp == 0) return -1;
        if (dst->cp_index == common_cp) return 0;
        *dst = vt_obj(common_cp);
        return 1;
    }

    /* 不同未初始化对象、int vs ref 等不可合并槽位放宽为 TOP。 */
    *dst = vt_top();
    return 1;
}

static VType ir_to_vt(SmtCp *cp, IrType t, const char *cls) {
    switch (t) {
        case TY_INT:
        case TY_BOOL:
        case TY_BYTE:
        case TY_CHAR:
        case TY_SHORT:
            return vt_int();
        case TY_LONG:
            return vt_long();
        case TY_FLOAT:
            return vt_float();
        case TY_DOUBLE:
            return vt_double();
        case TY_STRING:
            return vt_obj(cp->ensure_class(cp, "java/lang/String"));
        case TY_INT_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[I"));
        case TY_BOOL_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[Z"));
        case TY_BOOL_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[Z"));
        case TY_BOOL_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[Z"));
        case TY_BYTE_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[B"));
        case TY_CHAR_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[C"));
        case TY_SHORT_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[S"));
        case TY_LONG_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[J"));
        case TY_FLOAT_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[F"));
        case TY_DOUBLE_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[D"));
        case TY_STRING_ARRAY:
            return vt_obj(cp->ensure_class(cp, "[Ljava/lang/String;"));
        case TY_INT_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[I"));
        case TY_BYTE_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[B"));
        case TY_CHAR_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[C"));
        case TY_SHORT_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[S"));
        case TY_STRING_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[Ljava/lang/String;"));
        case TY_LONG_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[J"));
        case TY_FLOAT_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[F"));
        case TY_DOUBLE_ARRAY2:
            return vt_obj(cp->ensure_class(cp, "[[D"));
        case TY_INT_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[I"));
        case TY_BYTE_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[B"));
        case TY_CHAR_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[C"));
        case TY_SHORT_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[S"));
        case TY_STRING_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[Ljava/lang/String;"));
        case TY_LONG_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[J"));
        case TY_FLOAT_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[F"));
        case TY_DOUBLE_ARRAY3:
            return vt_obj(cp->ensure_class(cp, "[[[D"));
        case TY_REF_ARRAY: {
            char buf[256];
            const char *comp = cls && cls[0] ? cls : "java/lang/Object";
            snprintf(buf, sizeof(buf), "[L%s;", comp);
            return vt_obj(cp->ensure_class(cp, buf));
        }
        case TY_REF_ARRAY2: {
            char buf[256];
            const char *comp = cls && cls[0] ? cls : "java/lang/Object";
            snprintf(buf, sizeof(buf), "[[L%s;", comp);
            return vt_obj(cp->ensure_class(cp, buf));
        }
        case TY_REF_ARRAY3: {
            char buf[256];
            const char *comp = cls && cls[0] ? cls : "java/lang/Object";
            snprintf(buf, sizeof(buf), "[[[L%s;", comp);
            return vt_obj(cp->ensure_class(cp, buf));
        }
        case TY_OBJECT:
            if (cls && cls[0]) {
                return vt_obj(cp->ensure_class(cp, cls));
            }
            if (cp->this_class && cp->this_class[0]) {
                return vt_obj(cp->ensure_class(cp, cp->this_class));
            }
            return vt_top();
        default:
            return vt_top();
    }
}

static void frame_clear(Frame *f, uint16_t max_locals) {
    memset(f, 0, sizeof(*f));
    f->max_locals = max_locals;
    for (int i = 0; i < max_locals; i++) f->locals[i] = vt_top();
}

static int frame_equal(const Frame *a, const Frame *b) {
    if (a->sp != b->sp || a->max_locals != b->max_locals) return 0;
    for (int i = 0; i < a->max_locals; i++) {
        if (!vt_equal(a->locals[i], b->locals[i])) return 0;
    }
    for (int i = 0; i < a->sp; i++) {
        if (!vt_equal(a->stack[i], b->stack[i])) return 0;
    }
    return 1;
}

/* 入口帧（pc 0 的隐式/显式帧）对回边的要求是「可赋值」而非相等：
   循环体内新赋值的局部槽在入口帧里是 TOP，入口帧作为目标不变，
   与 javac 一样在 offset_delta=0 写入口帧即可。 */
static int vt_assignable_to(SmtCp *cp, VType src, VType dst) {
    if (dst.tag == VT_TOP) return 1;
    if (vt_equal(src, dst)) return 1;
    if (dst.tag == VT_OBJECT) {
        if (src.tag == VT_NULL) return 1;
        if (src.tag != VT_OBJECT) return 0;
        const char *sn = object_class_name(cp, src);
        const char *dn = object_class_name(cp, dst);
        if (!sn || !dn) return 0;
        if (strcmp(sn, dn) == 0) return 1;
        char common[512];
        if (cp->common_reference &&
            cp->common_reference(cp, sn, dn, common, sizeof(common)) == 0 &&
            common[0] && strcmp(common, dn) == 0)
            return 1;
        return 0;
    }
    return 0;
}

static int frame_assignable_to(SmtCp *cp, const Frame *src, const Frame *dst) {
    if (src->sp != dst->sp || src->max_locals != dst->max_locals) return 0;
    for (int i = 0; i < dst->max_locals; i++) {
        if (!vt_assignable_to(cp, src->locals[i], dst->locals[i])) return 0;
    }
    for (int i = 0; i < dst->sp; i++) {
        if (!vt_assignable_to(cp, src->stack[i], dst->stack[i])) return 0;
    }
    return 1;
}

static int frame_merge(SmtCp *cp, Frame *dst, const Frame *src) {
    if (dst->sp != src->sp || dst->max_locals != src->max_locals) return -1;
    int changed = 0;
    for (int i = 0; i < dst->max_locals; i++) {
        int r = vt_merge(cp, &dst->locals[i], src->locals[i]);
        if (r < 0) return -1;
        if (r) changed = 1;
    }
    for (int i = 0; i < dst->sp; i++) {
        int r = vt_merge(cp, &dst->stack[i], src->stack[i]);
        if (r < 0) return -1;
        if (r) changed = 1;
    }
    return changed;
}

static int push(Frame *f, VType t) {
    if (f->sp >= MAX_STACK) return -1;
    f->stack[f->sp++] = t;
    return 0;
}

static int pop(Frame *f, VType *out) {
    if (f->sp <= 0) return -1;
    if (out) *out = f->stack[--f->sp];
    else f->sp--;
    return 0;
}

static int pop_expect(Frame *f, uint8_t tag) {
    VType t;
    if (pop(f, &t) != 0) return -1;
    if (tag == VT_OBJECT) {
        if (t.tag != VT_OBJECT && t.tag != VT_NULL) return -1;
    } else if (t.tag != tag) {
        return -1;
    }
    return 0;
}

static int push_long(Frame *f) {
    if (push(f, vt_long()) != 0) return -1;
    return push(f, vt_top());
}

static int pop_long(Frame *f) {
    if (pop_expect(f, VT_TOP) != 0) return -1;
    return pop_expect(f, VT_LONG);
}

static int store_long_local(Frame *f, int slot) {
    if (pop_long(f) != 0) return -1;
    if (slot < 0 || slot + 1 >= f->max_locals) return -1;
    f->locals[slot] = vt_long();
    f->locals[slot + 1] = vt_top();
    return 0;
}

static int load_long_local(Frame *f, int slot) {
    if (slot < 0 || slot + 1 >= f->max_locals) return -1;
    return push_long(f);
}

static int push_double(Frame *f) {
    if (push(f, vt_double()) != 0) return -1;
    return push(f, vt_top());
}

static int pop_double(Frame *f) {
    if (pop_expect(f, VT_TOP) != 0) return -1;
    return pop_expect(f, VT_DOUBLE);
}

static int store_double_local(Frame *f, int slot) {
    if (pop_double(f) != 0) return -1;
    if (slot < 0 || slot + 1 >= f->max_locals) return -1;
    f->locals[slot] = vt_double();
    f->locals[slot + 1] = vt_top();
    return 0;
}

static int load_double_local(Frame *f, int slot) {
    if (slot < 0 || slot + 1 >= f->max_locals) return -1;
    return push_double(f);
}

static int push_cat(Frame *f, VType t) {
    if (t.tag == VT_LONG) return push_long(f);
    if (t.tag == VT_DOUBLE) return push_double(f);
    return push(f, t);
}

static int pop_cat(Frame *f, VType expect) {
    if (expect.tag == VT_LONG) return pop_long(f);
    if (expect.tag == VT_DOUBLE) return pop_double(f);
    if (expect.tag == VT_INT) return pop_expect(f, VT_INT);
    if (expect.tag == VT_FLOAT) return pop_expect(f, VT_FLOAT);
    return pop_expect(f, VT_OBJECT);
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static int16_t rd16s(const uint8_t *p) {
    return (int16_t)rd16(p);
}

static int32_t rd32s(const uint8_t *p) {
    return (int32_t)rd_u4(p);
}

static int switch_padding(uint32_t switch_pc) {
    return (int)((4 - ((switch_pc + 1) % 4)) % 4);
}

#define SMT_MAX_BRANCHES 512

static int tableswitch_insn_len(const uint8_t *code, uint32_t code_len, uint32_t pc) {
    int pad = switch_padding(pc);
    if (pc + 1 + (uint32_t)pad + 12 > code_len) return -1;
    int32_t low = rd32s(code + pc + 1 + (uint32_t)pad + 4);
    int32_t high = rd32s(code + pc + 1 + (uint32_t)pad + 8);
    if (low > high) return -1;
    int64_t n = (int64_t)high - (int64_t)low + 1;
    if (n < 0 || n > 0x100000) return -1;
    int64_t total = 1 + pad + 12 + n * 4;
    if ((int64_t)pc + total > (int64_t)code_len) return -1;
    return (int)total;
}

static int lookupswitch_insn_len(const uint8_t *code, uint32_t code_len, uint32_t pc) {
    int pad = switch_padding(pc);
    if (pc + 1 + (uint32_t)pad + 8 > code_len) return -1;
    int32_t npairs = rd32s(code + pc + 1 + (uint32_t)pad + 4);
    if (npairs < 0 || npairs > 0x100000) return -1;
    int64_t total = 1 + pad + 8 + (int64_t)npairs * 8;
    if ((int64_t)pc + total > (int64_t)code_len) return -1;
    return (int)total;
}

static void switch_collect_targets(const uint8_t *code, uint32_t code_len, uint32_t pc,
                                   uint8_t *is_target) {
    uint8_t op = code[pc];
    int pad = switch_padding(pc);
    const uint8_t *base = code + pc + 1 + (uint32_t)pad;
    if (op == 0xaa) {
        if (tableswitch_insn_len(code, code_len, pc) < 0) return;
        int32_t def = rd32s(base);
        int32_t low = rd32s(base + 4);
        int32_t high = rd32s(base + 8);
        int32_t dest = (int32_t)pc + def;
        if (dest >= 0 && (uint32_t)dest < code_len) is_target[dest] = 1;
        int64_t n = (int64_t)high - (int64_t)low + 1;
        const uint8_t *tab = base + 12;
        for (int64_t i = 0; i < n; i++) {
            dest = (int32_t)pc + rd32s(tab + (size_t)i * 4);
            if (dest >= 0 && (uint32_t)dest < code_len) is_target[dest] = 1;
        }
    } else if (op == 0xab) {
        if (lookupswitch_insn_len(code, code_len, pc) < 0) return;
        int32_t def = rd32s(base);
        int32_t npairs = rd32s(base + 4);
        int32_t dest = (int32_t)pc + def;
        if (dest >= 0 && (uint32_t)dest < code_len) is_target[dest] = 1;
        const uint8_t *pairs = base + 8;
        for (int32_t i = 0; i < npairs; i++) {
            dest = (int32_t)pc + rd32s(pairs + (size_t)i * 8 + 4);
            if (dest >= 0 && (uint32_t)dest < code_len) is_target[dest] = 1;
        }
    }
}

/* 解析字段/方法描述符中的一个类型；*p 前进。返回 0 成功 */
static int parse_field_type(SmtCp *cp, const char **p, VType *out) {
    const char *s = *p;
    if (!s || !*s) return -1;
    switch (*s) {
        case 'B': case 'C': case 'S': case 'I': case 'Z':
            *out = vt_int();
            (*p)++;
            return 0;
        case 'J':
            *out = vt_long();
            (*p)++;
            return 0;
        case 'F':
            *out = vt_float();
            (*p)++;
            return 0;
        case 'D':
            *out = vt_double();
            (*p)++;
            return 0;
        case 'V':
            *out = vt_top();
            (*p)++;
            return 0;
        case '[': {
            const char *start = s;
            s++;
            if (*s == 'L') {
                while (*s && *s != ';') s++;
                if (*s != ';') return -1;
                s++;
            } else if (*s) {
                s++;
            } else {
                return -1;
            }
            {
                size_t n = (size_t)(s - start);
                char *name = malloc(n + 1);
                if (!name) return -1;
                memcpy(name, start, n);
                name[n] = 0;
                uint16_t ci = cp->ensure_class(cp, name);
                free(name);
                if (!ci) return -1;
                *out = vt_obj(ci);
            }
            *p = s;
            return 0;
        }
        case 'L': {
            const char *start = s + 1;
            const char *end = strchr(start, ';');
            if (!end) return -1;
            size_t n = (size_t)(end - start);
            char *name = malloc(n + 1);
            if (!name) return -1;
            memcpy(name, start, n);
            name[n] = 0;
            uint16_t ci = cp->ensure_class(cp, name);
            free(name);
            if (!ci) return -1;
            *out = vt_obj(ci);
            *p = end + 1;
            return 0;
        }
        default:
            return -1;
    }
}

static int parse_method_desc(SmtCp *cp, const char *desc, VType *args, int *argc, VType *ret) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    *argc = 0;
    while (*p && *p != ')') {
        if (*argc >= 32) return -1;
        if (parse_field_type(cp, &p, &args[*argc]) != 0) return -1;
        if (args[*argc].tag != VT_TOP) (*argc)++;
        else return -1; /* void arg */
    }
    if (*p != ')') return -1;
    p++;
    if (parse_field_type(cp, &p, ret) != 0) return -1;
    return 0;
}

static const char *cp_nat_desc(SmtCp *cp, uint16_t nat_index) {
    if (cp->get_tag(cp, nat_index) != 12) return NULL;
    return cp->get_utf8(cp, cp->get_b(cp, nat_index));
}

static const char *cp_ref_desc(SmtCp *cp, uint16_t ref_index) {
    uint8_t tag = cp->get_tag(cp, ref_index);
    if (tag != 9 && tag != 10 && tag != 11) return NULL;
    return cp_nat_desc(cp, cp->get_b(cp, ref_index));
}

static const char *cp_ref_name(SmtCp *cp, uint16_t ref_index) {
    uint8_t tag = cp->get_tag(cp, ref_index);
    uint16_t nat_index;
    if (tag != 9 && tag != 10 && tag != 11) return NULL;
    nat_index = cp->get_b(cp, ref_index);
    if (cp->get_tag(cp, nat_index) != 12) return NULL;
    return cp->get_utf8(cp, cp->get_a(cp, nat_index));
}

static const char *cp_ref_owner(SmtCp *cp, uint16_t ref_index) {
    uint8_t tag = cp->get_tag(cp, ref_index);
    if (tag != 9 && tag != 10 && tag != 11) return NULL;
    return cp_class_name(cp, cp->get_a(cp, ref_index));
}

static void initialize_uninitialized_aliases(Frame *fr, VType recv) {
    if (!vt_is_uninitialized(recv)) return;

    for (int i = 0; i < fr->sp; i++) {
        if (vt_same_uninitialized(fr->stack[i], recv))
            fr->stack[i] = vt_obj(recv.cp_index);
    }
    for (int i = 0; i < fr->max_locals; i++) {
        if (vt_same_uninitialized(fr->locals[i], recv))
            fr->locals[i] = vt_obj(recv.cp_index);
    }
}

static int insn_length(const uint8_t *code, uint32_t code_len, uint32_t pc) {
    if (pc >= code_len) return -1;
    uint8_t op = code[pc];
    switch (op) {
        case 0x01:
        case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
        case 0x09: case 0x0a:
        case 0x0b: case 0x0c: case 0x0d: /* fconst_0/1/2 */
        case 0x0e: case 0x0f: /* dconst_0/1 */
        case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        case 0x1e: case 0x1f: case 0x20: case 0x21:
        case 0x22: case 0x23: case 0x24: case 0x25: /* fload_0..3 */
        case 0x26: case 0x27: case 0x28: case 0x29: /* dload_0..3 */
        case 0x2a: case 0x2b: case 0x2c: case 0x2d:
        case 0x2e: case 0x2f: case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35:
        case 0x3b: case 0x3c: case 0x3d: case 0x3e:
        case 0x3f: case 0x40: case 0x41: case 0x42:
        case 0x43: case 0x44: case 0x45: case 0x46: /* fstore_0..3 */
        case 0x47: case 0x48: case 0x49: case 0x4a: /* dstore_0..3 */
        case 0x4b: case 0x4c: case 0x4d: case 0x4e:
        case 0x4f: case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56:
        case 0x57: case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c:
        case 0x5d: case 0x5e: case 0x5f:
        case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67:
        case 0x68: case 0x69: case 0x6a: case 0x6b: case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d:
        case 0x7e: case 0x7f: case 0x80: case 0x81: case 0x82: case 0x83:
        case 0x85: case 0x86: case 0x87: case 0x88: case 0x89: case 0x8a:
        case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f: case 0x90:
        case 0x91: case 0x92: case 0x93:
        case 0x94: case 0x95: case 0x96: case 0x97: case 0x98:
        case 0xac: case 0xad: case 0xae: case 0xaf: case 0xb0: case 0xb1: case 0xbe: case 0xbf:
        case 0xc2: case 0xc3: /* monitorenter / monitorexit */
            return 1;
        case 0x10: case 0x12: case 0x15: case 0x16: case 0x17: case 0x18: case 0x19:
        case 0x36: case 0x37: case 0x38: case 0x39: case 0x3a: case 0xbc:
            return 2;
        case 0x13:   /* ldc_w */
        case 0x14:   /* ldc2_w */
            return 3;
        case 0xc5:   /* multianewarray：index + dimensions */
            return 4;
        case 0x11: case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e:
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4:
        case 0xa5: case 0xa6:
        case 0xa7: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6:
        case 0xb7: case 0xb8: case 0xbb: case 0xbd:
        case 0xc0: case 0xc1: case 0xc6: case 0xc7:
            return 3;
        case 0xb9:   /* invokeinterface：index + count + 0 */
        case 0xba:   /* invokedynamic：index + 两个保留字节 */
            return 5;
        case 0xaa:
            return tableswitch_insn_len(code, code_len, pc);
        case 0xab:
            return lookupswitch_insn_len(code, code_len, pc);
        default:
            return -1;
    }
}

static int collect_targets(const uint8_t *code, uint32_t code_len, uint8_t *is_target) {
    memset(is_target, 0, code_len);
    uint8_t *is_start = calloc(code_len, 1);
    if (!is_start) return -1;

    /* 第一遍：确认每条指令都能识别，并记下指令起始位置 */
    uint32_t pc = 0;
    while (pc < code_len) {
        int len = insn_length(code, code_len, pc);
        if (len < 0) {
            fprintf(stderr, "csgc: unknown opcode 0x%02x at pc %u\n", code[pc], pc);
            free(is_start);
            return -1;
        }
        is_start[pc] = 1;
        pc += (uint32_t)len;
    }

    /* 第二遍：分支目标必须落在 [0, code_len) 内，且必须是指令边界。
       越界或指向指令中间都说明生成阶段发了非法指令，必须报错：
       静默丢弃只会让产物在校验器那里才暴露。 */
    pc = 0;
    while (pc < code_len) {
        int len = insn_length(code, code_len, pc);
        uint8_t op = code[pc];
        if ((op >= 0x99 && op <= 0x9e) || op == 0xa7 ||
            (op >= 0x9f && op <= 0xa6) || op == 0xc6 || op == 0xc7) {
            int16_t off = rd16s(code + pc + 1);
            int32_t dest = (int32_t)pc + (int32_t)off;
            if (dest < 0 || (uint32_t)dest >= code_len || !is_start[dest]) {
                fprintf(stderr,
                        "csgc: internal error: branch target %d outside code "
                        "or not on an instruction boundary, at pc %u\n",
                        dest, pc);
                free(is_start);
                return -1;
            }
            is_target[dest] = 1;
        } else if (op == 0xaa || op == 0xab) {
            switch_collect_targets(code, code_len, pc, is_target);
        }
        pc += (uint32_t)len;
    }

    free(is_start);
    return 0;
}

static int install_target(SmtCp *cp, TargetFrame *tf, int *tf_count, uint32_t pc,
                          const Frame *fr,
                          int *work_pcs, int *work_n, int work_cap) {
    for (int i = 0; i < *tf_count; i++) {
        if (tf[i].pc == pc) {
            if (!tf[i].set) {
                tf[i].frame = *fr;
                tf[i].set = 1;
                if (*work_n < work_cap) work_pcs[(*work_n)++] = (int)pc;
                return 0;
            }
            if (frame_equal(&tf[i].frame, fr)) return 0;
            /* 尝试 merge；本子集冲突则失败 */
            Frame merged = tf[i].frame;
            int r = frame_merge(cp, &merged, fr);
            if (r < 0) {
                fprintf(stderr, "csgc: stack map conflict at pc %u\n", pc);
                return -1;
            }
            if (r) {
                tf[i].frame = merged;
                if (*work_n < work_cap) work_pcs[(*work_n)++] = (int)pc;
            }
            return 0;
        }
    }
    if (*tf_count >= 1024) return -1;
    tf[*tf_count].pc = pc;
    tf[*tf_count].frame = *fr;
    tf[*tf_count].set = 1;
    (*tf_count)++;
    if (*work_n < work_cap) work_pcs[(*work_n)++] = (int)pc;
    return 0;
}

static TargetFrame *find_target(TargetFrame *tf, int tf_count, uint32_t pc) {
    for (int i = 0; i < tf_count; i++) {
        if (tf[i].pc == pc && tf[i].set) return &tf[i];
    }
    return NULL;
}

static int apply_insn(SmtCp *cp, const uint8_t *code, uint32_t code_len, uint32_t pc,
                      Frame *fr, int *no_fallthrough,
                      uint32_t *branches, int *branch_count, int branch_cap) {
    *no_fallthrough = 0;
    *branch_count = 0;
    if (pc >= code_len) return -1;
    uint8_t op = code[pc];
    VType tmp;

    switch (op) {
        case 0x01: {
            VType n;
            n.tag = VT_NULL;
            n.cp_index = 0;
            n.new_pc = 0;
            return push(fr, n);
        }
        case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
            return push(fr, vt_int());
        case 0x09: case 0x0a: /* lconst_0/1 */
            return push_long(fr);
        case 0x0b: case 0x0c: case 0x0d: /* fconst_0/1/2 */
            return push(fr, vt_float());
        case 0x0e: case 0x0f: /* dconst_0/1 */
            return push_double(fr);
        case 0x10:
            return push(fr, vt_int());
        case 0x11:
            return push(fr, vt_int());
        case 0x14: { /* ldc2_w：CONSTANT_Long / CONSTANT_Double */
            uint16_t idx = rd16(code + pc + 1);
            uint8_t tag = cp->get_tag(cp, idx);
            if (tag == 5) return push_long(fr);
            if (tag == 6) return push_double(fr);
            fprintf(stderr, "csgc: unsupported ldc2_w cp tag %u\n", tag);
            return -1;
        }
        case 0x12: {
            uint8_t idx = code[pc + 1];
            uint8_t tag = cp->get_tag(cp, idx);
            if (tag == 3) return push(fr, vt_int());
            if (tag == 4) return push(fr, vt_float());
            if (tag == 8) {
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/String")));
            }
            /* Class / MethodType / MethodHandle：均按引用 */
            if (tag == 7)
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/Class")));
            if (tag == 15)
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/invoke/MethodType")));
            if (tag == 16)
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/invoke/MethodHandle")));
            fprintf(stderr, "csgc: unsupported ldc cp tag %u\n", tag);
            return -1;
        }
        case 0x13: {
            uint16_t idx = rd16(code + pc + 1);
            uint8_t tag = cp->get_tag(cp, idx);
            if (tag == 3) return push(fr, vt_int());
            if (tag == 4) return push(fr, vt_float());
            if (tag == 8) {
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/String")));
            }
            if (tag == 7)
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/Class")));
            if (tag == 15)
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/invoke/MethodType")));
            if (tag == 16)
                return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/invoke/MethodHandle")));
            fprintf(stderr, "csgc: unsupported ldc_w cp tag %u\n", tag);
            return -1;
        }
        case 0x15: {
            uint8_t slot = code[pc + 1];
            if (slot >= fr->max_locals) return -1;
            return push(fr, fr->locals[slot].tag == VT_TOP ? vt_int() : fr->locals[slot]);
        }
        case 0x16: {
            uint8_t slot = code[pc + 1];
            return load_long_local(fr, slot);
        }
        case 0x17: {
            uint8_t slot = code[pc + 1];
            if (slot >= fr->max_locals) return -1;
            return push(fr, fr->locals[slot].tag == VT_TOP ? vt_float() : fr->locals[slot]);
        }
        case 0x18: {
            uint8_t slot = code[pc + 1];
            return load_double_local(fr, slot);
        }
        case 0x19: {
            uint8_t slot = code[pc + 1];
            if (slot >= fr->max_locals) return -1;
            return push(fr, fr->locals[slot]);
        }
        case 0x1a: case 0x1b: case 0x1c: case 0x1d: {
            int slot = op - 0x1a;
            return push(fr, fr->locals[slot].tag == VT_TOP ? vt_int() : fr->locals[slot]);
        }
        case 0x1e: case 0x1f: case 0x20: case 0x21: /* lload_0..3 */
            return load_long_local(fr, op - 0x1e);
        case 0x22: case 0x23: case 0x24: case 0x25: { /* fload_0..3 */
            int slot = op - 0x22;
            return push(fr, fr->locals[slot].tag == VT_TOP ? vt_float() : fr->locals[slot]);
        }
        case 0x26: case 0x27: case 0x28: case 0x29: /* dload_0..3 */
            return load_double_local(fr, op - 0x26);
        case 0x2a: case 0x2b: case 0x2c: case 0x2d: {
            int slot = op - 0x2a;
            return push(fr, fr->locals[slot]);
        }
        case 0x2e: /* iaload */
        case 0x33: /* baload */
        case 0x34: /* caload */
        case 0x35: /* saload */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push(fr, vt_int());
        case 0x2f: /* laload */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push_long(fr);
        case 0x30: /* faload */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push(fr, vt_float());
        case 0x31: /* daload */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push_double(fr);
        case 0x32: { /* aaload */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop(fr, &tmp) != 0) return -1;
            if (tmp.tag != VT_OBJECT && tmp.tag != VT_NULL) return -1;
            /* 组件类型：[[I → [I；[Ljava/lang/String; → java/lang/String */
            const char *an = NULL;
            if (tmp.tag == VT_OBJECT && tmp.cp_index)
                an = cp->get_utf8(cp, cp->get_a(cp, tmp.cp_index));
            if (an && an[0] == '[') {
                const char *comp = an + 1;
                if (comp[0] == 'L') {
                    size_t n = strlen(comp);
                    if (n >= 2 && comp[n - 1] == ';') {
                        char *name = malloc(n - 1);
                        if (!name) return -1;
                        memcpy(name, comp + 1, n - 2);
                        name[n - 2] = 0;
                        uint16_t ci = cp->ensure_class(cp, name);
                        free(name);
                        return push(fr, vt_obj(ci));
                    }
                }
                return push(fr, vt_obj(cp->ensure_class(cp, comp)));
            }
            return push(fr, vt_obj(cp->ensure_class(cp, "java/lang/String")));
        }
        case 0x36: {
            uint8_t slot = code[pc + 1];
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (slot >= fr->max_locals) return -1;
            fr->locals[slot] = vt_int();
            return 0;
        }
        case 0x37: {
            uint8_t slot = code[pc + 1];
            return store_long_local(fr, slot);
        }
        case 0x38: {
            uint8_t slot = code[pc + 1];
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            if (slot >= fr->max_locals) return -1;
            fr->locals[slot] = vt_float();
            return 0;
        }
        case 0x39: {
            uint8_t slot = code[pc + 1];
            return store_double_local(fr, slot);
        }
        case 0x3a: {
            uint8_t slot = code[pc + 1];
            if (pop(fr, &tmp) != 0) return -1;
            if (tmp.tag != VT_OBJECT && tmp.tag != VT_NULL &&
                !vt_is_uninitialized(tmp)) return -1;
            if (slot >= fr->max_locals) return -1;
            fr->locals[slot] = tmp;
            return 0;
        }
        case 0x3b: case 0x3c: case 0x3d: case 0x3e: {
            int slot = op - 0x3b;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            fr->locals[slot] = vt_int();
            return 0;
        }
        case 0x3f: case 0x40: case 0x41: case 0x42: /* lstore_0..3 */
            return store_long_local(fr, op - 0x3f);
        case 0x43: case 0x44: case 0x45: case 0x46: { /* fstore_0..3 */
            int slot = op - 0x43;
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            fr->locals[slot] = vt_float();
            return 0;
        }
        case 0x47: case 0x48: case 0x49: case 0x4a: /* dstore_0..3 */
            return store_double_local(fr, op - 0x47);
        case 0x4b: case 0x4c: case 0x4d: case 0x4e: {
            int slot = op - 0x4b;
            if (pop(fr, &tmp) != 0) return -1;
            if (tmp.tag != VT_OBJECT && tmp.tag != VT_NULL &&
                !vt_is_uninitialized(tmp)) return -1;
            fr->locals[slot] = tmp;
            return 0;
        }
        case 0x4f: /* iastore */
        case 0x54: /* bastore */
        case 0x55: /* castore */
        case 0x56: /* sastore */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return 0;
        case 0x50: /* lastore */
            if (pop_long(fr) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return 0;
        case 0x51: /* fastore */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return 0;
        case 0x52: /* dastore */
            if (pop_double(fr) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return 0;
        case 0x53: /* aastore */
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return 0;
        case 0x57:
            return pop(fr, NULL);
        case 0x58: /* pop2 */
            if (pop(fr, NULL) != 0) return -1;
            return pop(fr, NULL);
        case 0x59: /* dup */
            if (fr->sp < 1) return -1;
            return push(fr, fr->stack[fr->sp - 1]);
        case 0x5c: { /* dup2：两个类别 1，或一个 long/double 的值槽+TOP */
            if (fr->sp < 2) return -1;
            VType a = fr->stack[fr->sp - 2];
            VType b = fr->stack[fr->sp - 1];
            if (push(fr, a) != 0) return -1;
            return push(fr, b);
        }
        case 0x5a: { /* dup_x1：..., v2, v1 -> v1, v2, v1（均为类别 1） */
            if (fr->sp < 2 || fr->sp + 1 > MAX_STACK) return -1;
            VType v1 = fr->stack[fr->sp - 1];
            VType v2 = fr->stack[fr->sp - 2];
            fr->stack[fr->sp - 2] = v1;
            fr->stack[fr->sp - 1] = v2;
            fr->stack[fr->sp] = v1;
            fr->sp++;
            return 0;
        }
        case 0x5b: { /* dup_x2：下方为两个类别 1，栈顶为一个类别 1 */
            if (fr->sp < 3 || fr->sp + 1 > MAX_STACK) return -1;
            VType a = fr->stack[fr->sp - 3];
            VType i = fr->stack[fr->sp - 2];
            VType v = fr->stack[fr->sp - 1];
            fr->stack[fr->sp - 3] = v;
            fr->stack[fr->sp - 2] = a;
            fr->stack[fr->sp - 1] = i;
            fr->stack[fr->sp] = v;
            fr->sp++;
            return 0;
        }
        case 0x5d: { /* dup2_x1：下方类别 1，栈顶为类别 2 */
            if (fr->sp < 3 || fr->sp + 2 > MAX_STACK) return -1;
            VType below = fr->stack[fr->sp - 3];
            VType low = fr->stack[fr->sp - 2];
            VType top = fr->stack[fr->sp - 1];
            fr->stack[fr->sp - 3] = low;
            fr->stack[fr->sp - 2] = top;
            fr->stack[fr->sp - 1] = below;
            fr->stack[fr->sp] = low;
            fr->stack[fr->sp + 1] = top;
            fr->sp += 2;
            return 0;
        }
        case 0x5e: { /* dup2_x2：下方两个类别 1，栈顶为类别 2 */
            if (fr->sp < 4 || fr->sp + 2 > MAX_STACK) return -1;
            VType a = fr->stack[fr->sp - 4];
            VType i = fr->stack[fr->sp - 3];
            VType low = fr->stack[fr->sp - 2];
            VType top = fr->stack[fr->sp - 1];
            fr->stack[fr->sp - 4] = low;
            fr->stack[fr->sp - 3] = top;
            fr->stack[fr->sp - 2] = a;
            fr->stack[fr->sp - 1] = i;
            fr->stack[fr->sp] = low;
            fr->stack[fr->sp + 1] = top;
            fr->sp += 2;
            return 0;
        }
        case 0x60: case 0x64: case 0x68: case 0x6c: case 0x70:
        case 0x78: case 0x7a: case 0x7c: case 0x7e: case 0x80: case 0x82:
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            return push(fr, vt_int());
        case 0x62: case 0x66: case 0x6a: case 0x6e: case 0x72: /* float 二元 */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            return push(fr, vt_float());
        case 0x63: case 0x67: case 0x6b: case 0x6f: case 0x73: /* double 二元 */
            if (pop_double(fr) != 0) return -1;
            if (pop_double(fr) != 0) return -1;
            return push_double(fr);
        case 0x61: case 0x65: case 0x69: case 0x6d: case 0x71:
        case 0x7f: case 0x81: case 0x83: /* long 二元算术/位运算 */
            if (pop_long(fr) != 0) return -1;
            if (pop_long(fr) != 0) return -1;
            return push_long(fr);
        case 0x79: case 0x7b: case 0x7d: /* lshl/lshr/lushr：右操作数是 int */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_long(fr) != 0) return -1;
            return push_long(fr);
        case 0x74:
            if (pop_expect(fr, VT_INT) != 0) return -1;
            return push(fr, vt_int());
        case 0x75: /* lneg */
            if (pop_long(fr) != 0) return -1;
            return push_long(fr);
        case 0x76: /* fneg */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            return push(fr, vt_float());
        case 0x77: /* dneg */
            if (pop_double(fr) != 0) return -1;
            return push_double(fr);
        case 0x85: /* i2l */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            return push_long(fr);
        case 0x86: /* i2f */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            return push(fr, vt_float());
        case 0x87: /* i2d */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            return push_double(fr);
        case 0x88: /* l2i */
            if (pop_long(fr) != 0) return -1;
            return push(fr, vt_int());
        case 0x89: /* l2f */
            if (pop_long(fr) != 0) return -1;
            return push(fr, vt_float());
        case 0x8a: /* l2d */
            if (pop_long(fr) != 0) return -1;
            return push_double(fr);
        case 0x8b: /* f2i */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            return push(fr, vt_int());
        case 0x8c: /* f2l */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            return push_long(fr);
        case 0x8d: /* f2d */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            return push_double(fr);
        case 0x8e: /* d2i */
            if (pop_double(fr) != 0) return -1;
            return push(fr, vt_int());
        case 0x8f: /* d2l */
            if (pop_double(fr) != 0) return -1;
            return push_long(fr);
        case 0x90: /* d2f */
            if (pop_double(fr) != 0) return -1;
            return push(fr, vt_float());
        case 0x91: /* i2b */
        case 0x92: /* i2c */
        case 0x93: /* i2s */
            if (pop_expect(fr, VT_INT) != 0) return -1;
            return push(fr, vt_int());
        case 0x94: /* lcmp */
            if (pop_long(fr) != 0) return -1;
            if (pop_long(fr) != 0) return -1;
            return push(fr, vt_int());
        case 0x95: case 0x96: /* fcmpl / fcmpg */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            return push(fr, vt_int());
        case 0x97: case 0x98: /* dcmpl / dcmpg */
            if (pop_double(fr) != 0) return -1;
            if (pop_double(fr) != 0) return -1;
            return push(fr, vt_int());
        case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: {
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (*branch_count < branch_cap) {
                branches[(*branch_count)++] =
                    (uint32_t)((int32_t)pc + (int32_t)rd16s(code + pc + 1));
            }
            return 0;
        }
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: {
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (pop_expect(fr, VT_INT) != 0) return -1;
            if (*branch_count < branch_cap) {
                branches[(*branch_count)++] =
                    (uint32_t)((int32_t)pc + (int32_t)rd16s(code + pc + 1));
            }
            return 0;
        }
        case 0xa5: case 0xa6: {
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            if (*branch_count < branch_cap) {
                branches[(*branch_count)++] =
                    (uint32_t)((int32_t)pc + (int32_t)rd16s(code + pc + 1));
            }
            return 0;
        }
        case 0xc6: case 0xc7: {
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            if (*branch_count < branch_cap) {
                branches[(*branch_count)++] =
                    (uint32_t)((int32_t)pc + (int32_t)rd16s(code + pc + 1));
            }
            return 0;
        }
        case 0xa7: {
            if (*branch_count < branch_cap) {
                branches[(*branch_count)++] =
                    (uint32_t)((int32_t)pc + (int32_t)rd16s(code + pc + 1));
            }
            *no_fallthrough = 1;
            return 0;
        }
        case 0xaa: {
            if (pop_expect(fr, VT_INT) != 0) return -1;
            int pad = switch_padding(pc);
            const uint8_t *base = code + pc + 1 + (uint32_t)pad;
            int32_t def = rd32s(base);
            int32_t low = rd32s(base + 4);
            int32_t high = rd32s(base + 8);
            int32_t dest = (int32_t)pc + def;
            if (*branch_count < branch_cap && dest >= 0 && (uint32_t)dest < code_len) {
                branches[(*branch_count)++] = (uint32_t)dest;
            }
            int64_t n = (int64_t)high - (int64_t)low + 1;
            const uint8_t *tab = base + 12;
            for (int64_t i = 0; i < n; i++) {
                dest = (int32_t)pc + rd32s(tab + (size_t)i * 4);
                if (*branch_count < branch_cap && dest >= 0 && (uint32_t)dest < code_len) {
                    branches[(*branch_count)++] = (uint32_t)dest;
                }
            }
            *no_fallthrough = 1;
            return 0;
        }
        case 0xab: {
            if (pop_expect(fr, VT_INT) != 0) return -1;
            int pad = switch_padding(pc);
            const uint8_t *base = code + pc + 1 + (uint32_t)pad;
            int32_t def = rd32s(base);
            int32_t npairs = rd32s(base + 4);
            int32_t dest = (int32_t)pc + def;
            if (*branch_count < branch_cap && dest >= 0 && (uint32_t)dest < code_len) {
                branches[(*branch_count)++] = (uint32_t)dest;
            }
            const uint8_t *pairs = base + 8;
            for (int32_t i = 0; i < npairs; i++) {
                dest = (int32_t)pc + rd32s(pairs + (size_t)i * 8 + 4);
                if (*branch_count < branch_cap && dest >= 0 && (uint32_t)dest < code_len) {
                    branches[(*branch_count)++] = (uint32_t)dest;
                }
            }
            *no_fallthrough = 1;
            return 0;
        }
        case 0xac:
            if (pop_expect(fr, VT_INT) != 0) return -1;
            *no_fallthrough = 1;
            return 0;
        case 0xad: /* lreturn */
            if (pop_long(fr) != 0) return -1;
            *no_fallthrough = 1;
            return 0;
        case 0xae: /* freturn */
            if (pop_expect(fr, VT_FLOAT) != 0) return -1;
            *no_fallthrough = 1;
            return 0;
        case 0xaf: /* dreturn */
            if (pop_double(fr) != 0) return -1;
            *no_fallthrough = 1;
            return 0;
        case 0xb0: /* areturn：引用返回值 */
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            *no_fallthrough = 1;
            return 0;
        case 0xb1:
            *no_fallthrough = 1;
            return 0;
        case 0xbf: /* athrow */
            if (pop(fr, &tmp) != 0) return -1;
            if (tmp.tag != VT_OBJECT && tmp.tag != VT_NULL) return -1;
            *no_fallthrough = 1;
            return 0;
        case 0xb2: {
            uint16_t idx = rd16(code + pc + 1);
            const char *desc = cp_ref_desc(cp, idx);
            if (!desc) return -1;
            const char *p = desc;
            VType ft;
            if (parse_field_type(cp, &p, &ft) != 0) return -1;
            return push_cat(fr, ft);
        }
        case 0xb3: {
            uint16_t idx = rd16(code + pc + 1);
            const char *desc = cp_ref_desc(cp, idx);
            if (!desc) return -1;
            const char *p = desc;
            VType ft;
            if (parse_field_type(cp, &p, &ft) != 0) return -1;
            return pop_cat(fr, ft);
        }
        case 0xb4: {
            uint16_t idx = rd16(code + pc + 1);
            const char *desc = cp_ref_desc(cp, idx);
            if (!desc) return -1;
            const char *p = desc;
            VType ft;
            if (parse_field_type(cp, &p, &ft) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push_cat(fr, ft);
        }
        case 0xb5: {
            uint16_t idx = rd16(code + pc + 1);
            const char *desc = cp_ref_desc(cp, idx);
            if (!desc) return -1;
            const char *p = desc;
            VType ft;
            if (parse_field_type(cp, &p, &ft) != 0) return -1;
            if (pop_cat(fr, ft) != 0) return -1;
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return 0;
        }
        case 0xbb: {
            uint16_t cls = rd16(code + pc + 1);
            const char *name = NULL;
            if (cp->get_tag(cp, cls) == 7)
                name = cp->get_utf8(cp, cp->get_a(cp, cls));
            if (!name) return -1;
            return push(fr, vt_uninitialized(cp->ensure_class(cp, name), pc));
        }
        case 0xb6: case 0xb7: case 0xb8: case 0xb9: {
            uint16_t idx = rd16(code + pc + 1);
            const char *desc = cp_ref_desc(cp, idx);
            const char *method_name = cp_ref_name(cp, idx);
            if (!desc || !method_name) return -1;
            VType args[32], ret, recv;
            int argc = 0;
            if (parse_method_desc(cp, desc, args, &argc, &ret) != 0) {
                if (getenv("CSGC_DEBUG_SMT"))
                    fprintf(stderr, "[SMT-INV] parse fail op=%02x name=%s desc=%s sp=%d\n",
                            op, method_name, desc, fr->sp);
                return -1;
            }
            for (int i = argc - 1; i >= 0; i--) {
                if (pop_cat(fr, args[i]) != 0) {
                    if (getenv("CSGC_DEBUG_SMT"))
                        fprintf(stderr, "[SMT-INV] arg pop fail op=%02x name=%s desc=%s i=%d sp=%d top=%d\n",
                                op, method_name, desc, i, fr->sp,
                                fr->sp > 0 ? fr->stack[fr->sp - 1].tag : -1);
                    return -1;
                }
            }
            recv = vt_top();
            if (op != 0xb8) {
                if (pop(fr, &recv) != 0) {
                    if (getenv("CSGC_DEBUG_SMT"))
                        fprintf(stderr, "[SMT-INV] recv pop fail op=%02x name=%s desc=%s sp=%d\n",
                                op, method_name, desc, fr->sp);
                    return -1;
                }
                if (op == 0xb7 && strcmp(method_name, "<init>") == 0) {
                    /* JVMS 4.10.1.9：<init> 只能作用于 NEW 产生的未初始化对象
                       或构造器入口的 uninitializedThis；后者目标限本类或直接父类。 */
                    const char *owner = cp_ref_owner(cp, idx);
                    if (!owner) return -1;
                    if (recv.tag == VT_UNINIT) {
                        const char *alloc = cp_class_name(cp, recv.cp_index);
                        if (!alloc || strcmp(owner, alloc) != 0) return -1;
                    } else if (recv.tag == VT_UNINIT_THIS) {
                        int is_this = cp->this_class &&
                                      strcmp(owner, cp->this_class) == 0;
                        int is_super = cp->super_class &&
                                       strcmp(owner, cp->super_class) == 0;
                        if (!is_this && !is_super) return -1;
                    } else {
                        return -1;
                    }
                    /* 初始化完成后，局部槽/操作数栈里同一对象的别名全部
                       变为已初始化的本类/被构造类类型。 */
                    initialize_uninitialized_aliases(fr, recv);
                } else {
                    /* 普通 invokevirtual / invokespecial / invokeinterface
                       不能把未初始化对象当作已初始化接收者。 */
                    if (recv.tag != VT_OBJECT && recv.tag != VT_NULL) {
                        if (getenv("CSGC_DEBUG_SMT"))
                            fprintf(stderr, "[SMT-INV] recv tag fail op=%02x name=%s desc=%s recvtag=%d\n",
                                    op, method_name, desc, recv.tag);
                        return -1;
                    }
                }
            }
            if (ret.tag != VT_TOP) return push_cat(fr, ret);
            return 0;
        }
        case 0xbc: {
            if (pop_expect(fr, VT_INT) != 0) return -1;
            uint8_t atype = code[pc + 1];
            const char *aname = "[I";
            if (atype == 4) aname = "[Z";
            else if (atype == 8) aname = "[B";
            else if (atype == 5) aname = "[C";
            else if (atype == 9) aname = "[S";
            else if (atype == 11) aname = "[J";
            else if (atype == 6) aname = "[F";
            else if (atype == 7) aname = "[D";
            else if (atype != 10) return -1;
            return push(fr, vt_obj(cp->ensure_class(cp, aname)));
        }
        case 0xbd: {
            if (pop_expect(fr, VT_INT) != 0) return -1;
            uint16_t cls = rd16(code + pc + 1);
            /* anewarray: 操作数是元素类型 Class；数组类型是 [L...; 或 [I */
            const char *elem = NULL;
            if (cp->get_tag(cp, cls) == 7)
                elem = cp->get_utf8(cp, cp->get_a(cp, cls));
            if (!elem) return -1;
            if (strcmp(elem, "java/lang/String") == 0) {
                return push(fr, vt_obj(cp->ensure_class(cp, "[Ljava/lang/String;")));
            }
            {
                size_t n = strlen(elem);
                /* 非数组元素要写 '[' 'L' elem ';' '\0'：需要 n + 4 字节，
                   之前 n + 3 会越界写空字节破坏堆（cygwin 下后续 malloc abort）。 */
                char *an = malloc(n + 4);
                if (!an) return -1;
                an[0] = '[';
                if (elem[0] == '[') {
                    memcpy(an + 1, elem, n + 1);
                } else {
                    an[1] = 'L';
                    memcpy(an + 2, elem, n);
                    an[2 + n] = ';';
                    an[3 + n] = 0;
                }
                uint16_t ai = cp->ensure_class(cp, an);
                free(an);
                return push(fr, vt_obj(ai));
            }
        }
        case 0xc5: { /* multianewarray */
            uint8_t dims = code[pc + 3];
            for (uint8_t i = 0; i < dims; i++) {
                if (pop_expect(fr, VT_INT) != 0) return -1;
            }
            uint16_t cls = rd16(code + pc + 1);
            const char *aname = NULL;
            if (cp->get_tag(cp, cls) == 7)
                aname = cp->get_utf8(cp, cp->get_a(cp, cls));
            if (!aname) return -1;
            return push(fr, vt_obj(cp->ensure_class(cp, aname)));
        }
        case 0xbe:
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push(fr, vt_int());
        case 0xc2: /* monitorenter */
        case 0xc3: /* monitorexit */
            return pop_expect(fr, VT_OBJECT);
        case 0xc0: {
            uint16_t cls = rd16(code + pc + 1);
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            const char *name = NULL;
            if (cp->get_tag(cp, cls) == 7)
                name = cp->get_utf8(cp, cp->get_a(cp, cls));
            if (!name) return -1;
            return push(fr, vt_obj(cp->ensure_class(cp, name)));
        }
        case 0xc1: {
            if (pop_expect(fr, VT_OBJECT) != 0) return -1;
            return push(fr, vt_int());
        }
        case 0xba: {
            /* 调用点的类型完全由 InvokeDynamic 的 NameAndType 描述符决定 */
            uint16_t idx = rd16(code + pc + 1);
            if (cp->get_tag(cp, idx) != 18) return -1;
            const char *desc = cp_nat_desc(cp, cp->get_b(cp, idx));
            if (!desc) return -1;
            VType args[32], ret;
            int argc = 0;
            if (parse_method_desc(cp, desc, args, &argc, &ret) != 0) return -1;
            for (int i = argc - 1; i >= 0; i--) {
                if (pop_cat(fr, args[i]) != 0) return -1;
            }
            if (ret.tag != VT_TOP) return push_cat(fr, ret);
            return 0;
        }
        default:
            fprintf(stderr, "csgc: unknown opcode 0x%02x at pc %u for stack map\n", op, pc);
            return -1;
    }
}

/* 受保护区间内每条指令都可能转入 handler：用指令前局部变量 + Throwable */
static int merge_exc_handlers(SmtCp *cp, uint32_t pc, const Frame *fr_before,
                              const SmtExcRange *exc_ranges, int exc_count,
                              TargetFrame *tf, int *tf_count,
                              int *work_pcs, int *work_n, int work_cap) {
    if (!exc_ranges || exc_count <= 0) return 0;
    for (int i = 0; i < exc_count; i++) {
        if (pc < exc_ranges[i].start_pc || pc >= exc_ranges[i].end_pc) continue;
        /* handler 帧的操作数栈类型就是异常表的 catch_type（JVMS 4.10.1.9）；
           catch-all（finally）用 Throwable。 */
        uint16_t thr = 0;
        if (exc_ranges[i].catch_type &&
            cp->get_tag(cp, exc_ranges[i].catch_type) == 7) {
            const char *nm = cp->get_utf8(cp, cp->get_a(cp, exc_ranges[i].catch_type));
            if (nm) thr = cp->ensure_class(cp, nm);
        }
        if (thr == 0) thr = cp->ensure_class(cp, "java/lang/Throwable");
        if (thr == 0) return -1;
        Frame hf = *fr_before;
        /* JVMS 4.10.1.9：异常边进入 handler 时，局部槽中的未初始化对象
           可能因构造器尚未完成而不可用，统一失效为 TOP 再参与帧合并。 */
        for (int li = 0; li < hf.max_locals; li++) {
            if (hf.locals[li].tag == VT_UNINIT ||
                hf.locals[li].tag == VT_UNINIT_THIS)
                hf.locals[li] = vt_top();
        }
        hf.sp = 0;
        if (push(&hf, vt_obj(thr)) != 0) return -1;
        if (install_target(cp, tf, tf_count, exc_ranges[i].handler_pc, &hf,
                           work_pcs, work_n, work_cap) != 0)
            return -1;
        /* 多 catch 合并时若缺失部分平台类的继承信息，common superclass 会
           退化成 Object；catch 类型必为 Throwable 子类，至少应保持 Throwable。 */
        TargetFrame *ht = find_target(tf, *tf_count, exc_ranges[i].handler_pc);
        if (ht && ht->frame.sp > 0) {
            VType *tp = &ht->frame.stack[ht->frame.sp - 1];
            const char *tn = object_class_name(cp, *tp);
            if (tp->tag == VT_OBJECT && tn && strcmp(tn, "java/lang/Object") == 0) {
                uint16_t tcp = cp->ensure_class(cp, "java/lang/Throwable");
                if (tcp) *tp = vt_obj(tcp);
            }
        }
    }
    return 0;
}

static int process_block(SmtCp *cp, const uint8_t *code, uint32_t code_len,
                         uint8_t *is_target, uint32_t start_pc, Frame start_frame,
                         TargetFrame *tf, int *tf_count,
                         int *work_pcs, int *work_n, int work_cap,
                         const Frame *entry_frame,
                         const SmtExcRange *exc_ranges, int exc_count) {
    uint32_t pc = start_pc;
    Frame fr = start_frame;
    while (pc < code_len) {
        if (is_target[pc] && pc != start_pc) {
            if (pc == 0) {
                if (!frame_assignable_to(cp, &fr, entry_frame)) {
                    fprintf(stderr, "csgc: stack map conflict at pc 0\n");
                    return -1;
                }
            } else if (install_target(cp, tf, tf_count, pc, &fr, work_pcs, work_n, work_cap) != 0) {
                if (getenv("CSGC_DEBUG_SMT"))
                    fprintf(stderr, "[SMT-FAIL] install_target pc=%u\n", pc);
                return -1;
            }
            return 0;
        }

        Frame fr_before = fr;
        int no_ft = 0;
        uint32_t br_list[SMT_MAX_BRANCHES];
        int br_n = 0;
        if (apply_insn(cp, code, code_len, pc, &fr, &no_ft, br_list, &br_n,
                       SMT_MAX_BRANCHES) != 0) {
            if (getenv("CSGC_DEBUG_SMT")) {
                fprintf(stderr, "[SMT-FAIL] apply_insn pc=%u op=%02x sp=%d", pc, code[pc], fr.sp);
                if (fr.sp > 0) {
                    VType *tp = &fr.stack[fr.sp - 1];
                    fprintf(stderr, " top(tag=%d cp=%u%s%s)", tp->tag, tp->cp_index,
                            (tp->tag == VT_OBJECT && object_class_name(cp, *tp))
                                ? " cls=" : "",
                            (tp->tag == VT_OBJECT && object_class_name(cp, *tp))
                                ? object_class_name(cp, *tp) : "");
                }
                for (int li = 0; li < fr.max_locals && li < 6; li++)
                    fprintf(stderr, " L%d(tag=%d cp=%u)", li, fr.locals[li].tag,
                            fr.locals[li].cp_index);
                fprintf(stderr, "\n");
            }
            return -1;
        }
        if (merge_exc_handlers(cp, pc, &fr_before, exc_ranges, exc_count,
                               tf, tf_count, work_pcs, work_n, work_cap) != 0)
            return -1;

        int len = insn_length(code, code_len, pc);
        if (len < 0) return -1;

        for (int bi = 0; bi < br_n; bi++) {
            uint32_t br_to = br_list[bi];
            if (br_to == 0) {
                if (!frame_assignable_to(cp, &fr, entry_frame)) {
                    fprintf(stderr, "csgc: stack map conflict branching to pc 0\n");
                    return -1;
                }
            } else if (br_to < code_len) {
                if (install_target(cp, tf, tf_count, br_to, &fr, work_pcs, work_n, work_cap) != 0)
                    return -1;
            } else {
                return -1;
            }
        }

        if (no_ft) return 0;
        pc += (uint32_t)len;

        if (pc < code_len && is_target[pc]) {
            if (install_target(cp, tf, tf_count, pc, &fr, work_pcs, work_n, work_cap) != 0)
                return -1;
            return 0;
        }
    }
    return 0;
}

static int locals_live_count(const Frame *fr) {
    int n = fr->max_locals;
    while (n > 0 && fr->locals[n - 1].tag == VT_TOP) {
        /* long/double 的第二槽固定编码为 TOP，不能当作死槽裁掉。 */
        if (n >= 2 && (fr->locals[n - 2].tag == VT_LONG ||
                       fr->locals[n - 2].tag == VT_DOUBLE)) {
            break;
        }
        n--;
    }
    return n;
}

static void write_u1(uint8_t **p, uint8_t v) { *(*p)++ = v; }
static void write_u2(uint8_t **p, uint16_t v) {
    *(*p)++ = (uint8_t)(v >> 8);
    *(*p)++ = (uint8_t)v;
}

static void write_vt(uint8_t **p, VType t) {
    write_u1(p, t.tag);
    if (t.tag == VT_OBJECT) write_u2(p, t.cp_index);
    if (t.tag == VT_UNINIT) write_u2(p, t.new_pc);
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a;
    uint32_t y = *(const uint32_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

int smt_build(const uint8_t *code, uint32_t code_len,
              uint16_t max_stack, uint16_t max_locals,
              const IrType *entry_locals, const char **entry_local_cls,
              int entry_local_count,
              const SmtExcRange *exc_ranges, int exc_count,
              SmtCp *cp,
              uint8_t **out_attr, uint32_t *out_len) {
    (void)max_stack;
    if (!out_attr || !out_len || !cp || !code) return -1;
    *out_attr = NULL;
    *out_len = 0;
    if (code_len == 0) return 0;
    if (max_locals > MAX_LOCALS) return -1;

    uint8_t *is_target = calloc(code_len, 1);
    if (!is_target) return -1;
    if (collect_targets(code, code_len, is_target) != 0) {
        free(is_target);
        return -1;
    }
    if (exc_ranges && exc_count > 0) {
        for (int h = 0; h < exc_count; h++) {
            uint32_t hp = exc_ranges[h].handler_pc;
            if (hp < code_len) is_target[hp] = 1;
        }
    }

    int any_target = 0;
    for (uint32_t i = 0; i < code_len; i++) {
        if (is_target[i]) { any_target = 1; break; }
    }
    if (!any_target) {
        free(is_target);
        return 0;
    }

    Frame entry;
    frame_clear(&entry, max_locals);
    int first_local = 0;
    if (cp->is_constructor && entry_local_count > 0 &&
        entry_locals[0] == TY_OBJECT) {
        if (!cp->this_class || !cp->this_class[0]) {
            free(is_target);
            return -1;
        }
        uint16_t self = cp->ensure_class(cp, cp->this_class);
        if (self == 0) {
            free(is_target);
            return -1;
        }
        entry.locals[0] = vt_uninitialized_this(self);
        first_local = 1;
    }
    for (int i = first_local; i < entry_local_count && i < max_locals; i++) {
        const char *cls = entry_local_cls ? entry_local_cls[i] : NULL;
        entry.locals[i] = ir_to_vt(cp, entry_locals[i], cls);
        if (entry.locals[i].tag == VT_OBJECT && entry.locals[i].cp_index == 0) {
            free(is_target);
            return -1;
        }
    }

    TargetFrame *tf = calloc(1024, sizeof(*tf));
    int tf_count = 0;
    int work_pcs[1024];
    int work_n = 0;
    if (!tf) {
        free(is_target);
        return -1;
    }

    /* handler 帧由受保护区间的异常边合并得到（含 mid-method 局部如 $sync），
       不再用入口帧预装——否则 TOP 与引用合并仍为 TOP，monitorexit 会失败 */

    if (process_block(cp, code, code_len, is_target, 0, entry,
                      tf, &tf_count, work_pcs, &work_n, 1024, &entry,
                      exc_ranges, exc_count) != 0) {
        free(tf);
        free(is_target);
        return -1;
    }

    int guard = 0;
    while (work_n > 0 && guard++ < 100000) {
        int pc = work_pcs[--work_n];
        TargetFrame *t = find_target(tf, tf_count, (uint32_t)pc);
        if (!t) continue;
        if (process_block(cp, code, code_len, is_target, (uint32_t)pc, t->frame,
                          tf, &tf_count, work_pcs, &work_n, 1024, &entry,
                          exc_ranges, exc_count) != 0) {
            free(tf);
            free(is_target);
            return -1;
        }
    }

    /* 回边指向 pc 0 时，校验器要求一条显式的 offset_delta = 0 帧。
       该帧就是入口帧（process_block 已校验过回边帧与入口帧一致）。 */
    if (is_target[0]) {
        if (tf_count >= 1024 || find_target(tf, tf_count, 0) != NULL) {
            free(tf);
            free(is_target);
            return -1;
        }
        tf[tf_count].pc = 0;
        tf[tf_count].frame = entry;
        tf[tf_count].set = 1;
        tf_count++;
    }

    /* 收集需写出的帧。pc 0 也要写：它一旦成为回边目标，
       校验器就要求有一条 offset_delta = 0 的帧（javac 同样如此）。 */
    uint32_t pcs[1024];
    int npc = 0;
    for (int i = 0; i < tf_count; i++) {
        if (!tf[i].set) continue;
        if (npc >= 1024) break;
        pcs[npc++] = tf[i].pc;
    }
    qsort(pcs, (size_t)npc, sizeof(pcs[0]), cmp_u32);

    if (npc == 0) {
        free(tf);
        free(is_target);
        return 0;
    }

    /* 估算大小：每帧最坏 full_frame */
    size_t cap = 2 + (size_t)npc * (7 + (size_t)max_locals * 3 + MAX_STACK * 3);
    uint8_t *buf = malloc(cap);
    if (!buf) {
        free(tf);
        free(is_target);
        return -1;
    }
    uint8_t *p = buf;
    write_u2(&p, (uint16_t)npc);

    uint32_t prev_pc = 0;
    int first = 1;
    for (int i = 0; i < npc; i++) {
        TargetFrame *t = find_target(tf, tf_count, pcs[i]);
        if (!t) {
            free(buf);
            free(tf);
            free(is_target);
            return -1;
        }
        uint32_t offset_delta;
        if (first) {
            offset_delta = pcs[i];
            first = 0;
        } else {
            offset_delta = pcs[i] - prev_pc - 1;
        }
        prev_pc = pcs[i];

        int local_slots = locals_live_count(&t->frame);
        int nlocals = 0;
        for (int j = 0; j < local_slots; j++) {
            nlocals++;
            if ((t->frame.locals[j].tag == VT_LONG ||
                 t->frame.locals[j].tag == VT_DOUBLE) &&
                j + 1 < local_slots && t->frame.locals[j + 1].tag == VT_TOP) {
                j++;
            }
        }

        int nstack = 0;
        for (int j = 0; j < t->frame.sp; j++) {
            nstack++;
            if ((t->frame.stack[j].tag == VT_LONG ||
                 t->frame.stack[j].tag == VT_DOUBLE) &&
                j + 1 < t->frame.sp && t->frame.stack[j + 1].tag == VT_TOP) {
                j++;
            }
        }

        write_u1(&p, 255); /* full_frame */
        write_u2(&p, (uint16_t)offset_delta);
        write_u2(&p, (uint16_t)nlocals);
        for (int j = 0; j < local_slots; j++) {
            write_vt(&p, t->frame.locals[j]);
            if ((t->frame.locals[j].tag == VT_LONG ||
                 t->frame.locals[j].tag == VT_DOUBLE) &&
                j + 1 < local_slots && t->frame.locals[j + 1].tag == VT_TOP) {
                j++;
            }
        }
        write_u2(&p, (uint16_t)nstack);
        for (int j = 0; j < t->frame.sp; j++) {
            write_vt(&p, t->frame.stack[j]);
            if ((t->frame.stack[j].tag == VT_LONG ||
                 t->frame.stack[j].tag == VT_DOUBLE) &&
                j + 1 < t->frame.sp && t->frame.stack[j + 1].tag == VT_TOP) {
                j++;
            }
        }
    }

    *out_len = (uint32_t)(p - buf);
    *out_attr = buf;
    free(tf);
    free(is_target);
    return 0;
}
