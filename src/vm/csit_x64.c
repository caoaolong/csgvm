#include "csit.h"
#include <stddef.h>

#if CSIT_ARCH_X64

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#endif

/* ===== 编译期结构体内存布局静态校验 =====
 * 确保机器码中直接寻址的结构体偏移和槽宽假设与 C 编译器完全一致。 */
_Static_assert(sizeof(Value) == 16, "Value size must be 16 bytes");
_Static_assert(offsetof(Value, kind) == 0, "Value.kind offset must be 0");
_Static_assert(offsetof(Value, data) == 8, "Value.data offset must be 8");
_Static_assert(offsetof(Value, ldata) == 8, "Value.ldata offset must be 8");
_Static_assert(offsetof(Value, fdata) == 8, "Value.fdata offset must be 8");
_Static_assert(offsetof(Value, ddata) == 8, "Value.ddata offset must be 8");

_Static_assert(sizeof(ClValue) == 16, "ClValue size must be 16 bytes");
_Static_assert(offsetof(ClValue, kind) == 0, "ClValue.kind offset must be 0");
_Static_assert(offsetof(ClValue, data) == 8, "ClValue.data offset must be 8");
_Static_assert(offsetof(ClValue, ldata) == 8, "ClValue.ldata offset must be 8");

_Static_assert(HEAP_BLOCK_SIZE == 65536, "HEAP_BLOCK_SIZE must be 65536 for >>16/&0xFFFF");

#define OFF_FRAME_LOCALS     ((int32_t)offsetof(Frame, locals))
#define OFF_FRAME_STACK      ((int32_t)offsetof(Frame, stack))
#define OFF_FRAME_STACK_CAP  ((int32_t)offsetof(Frame, stack_cap))
#define OFF_FRAME_SP         ((int32_t)offsetof(Frame, sp))
#define OFF_FRAME_PC         ((int32_t)offsetof(Frame, pc))

#define OFF_VM_HEAP_COUNT       ((int32_t)offsetof(Vm, heap_count))
#define OFF_VM_HEAP_BASE        ((int32_t)offsetof(Vm, heap_base))
#define OFF_VM_HEAP_USED        ((int32_t)offsetof(Vm, heap_used))
#define OFF_VM_HEAP_COMMITTED   ((int32_t)offsetof(Vm, heap_committed))
#define OFF_VM_ARENA_HEAD       ((int32_t)offsetof(Vm, arena_head))
#define OFF_ARENA_USED          ((int32_t)offsetof(VmArenaChunk, used))
#define OFF_ARENA_CAP           ((int32_t)offsetof(VmArenaChunk, cap))
#define OFF_ARENA_DATA          ((int32_t)offsetof(VmArenaChunk, data))

#define OFF_OBJ_KIND        ((int32_t)offsetof(Obj, kind))
#define OFF_OBJ_IS_FAKE     ((int32_t)offsetof(Obj, is_fake))
#define OFF_OBJ_ELEM_KIND   ((int32_t)offsetof(Obj, elem_kind))
#define OFF_OBJ_TEXT_OWNED  ((int32_t)offsetof(Obj, text_owned))
#define OFF_OBJ_CP_INDEX    ((int32_t)offsetof(Obj, cp_index))
#define OFF_OBJ_LENGTH      ((int32_t)offsetof(Obj, length))
#define OFF_OBJ_TEXT        ((int32_t)offsetof(Obj, text))
#define OFF_OBJ_NATIVE_FD   ((int32_t)offsetof(Obj, native_fd))
#define OFF_OBJ_NATIVE_AUX  ((int32_t)offsetof(Obj, native_aux))
#define OFF_OBJ_NATIVE_HANDLE ((int32_t)offsetof(Obj, native_handle))
#define OFF_OBJ_INTS        ((int32_t)offsetof(Obj, ints))
#define OFF_OBJ_LONGS       ((int32_t)offsetof(Obj, longs))
#define OFF_OBJ_FLOATS      ((int32_t)offsetof(Obj, floats))
#define OFF_OBJ_DOUBLES     ((int32_t)offsetof(Obj, doubles))
#define OFF_OBJ_REFS        ((int32_t)offsetof(Obj, refs))
#define OFF_OBJ_INST_CLASS  ((int32_t)offsetof(Obj, inst_class))
#define OFF_OBJ_SLOT_COUNT  ((int32_t)offsetof(Obj, slot_count))
#define OFF_OBJ_MONITOR_CNT ((int32_t)offsetof(Obj, monitor_count))
#define OFF_OBJ_SLOTS       ((int32_t)offsetof(Obj, slots))
#define OFF_OBJ_INLINE_SLOTS ((int32_t)offsetof(Obj, inline_slots))
#define OFF_OBJ_OWNER_LC    ((int32_t)offsetof(Obj, owner_lc))
#define OFF_OBJ_FIELD_DESC  ((int32_t)offsetof(Obj, field_desc))

#define OFF_LC_INIT_STATE   ((int32_t)offsetof(LoadedClass, init_state))
#define OFF_LC_STATICS      ((int32_t)offsetof(LoadedClass, statics))
#define OFF_LC_HASH_IMPL    ((int32_t)offsetof(LoadedClass, hash_impl))
#define OFF_LC_EQUALS_IMPL  ((int32_t)offsetof(LoadedClass, equals_impl))
#define OFF_LC_CLASS_OBJ_H1 ((int32_t)offsetof(LoadedClass, class_obj_h1))
#define OFF_LC_SUPER        ((int32_t)offsetof(LoadedClass, super))
#define OFF_LC_SUPER_LINKED ((int32_t)offsetof(LoadedClass, super_linked))
#define OFF_LC_IS_OBJECT_CLASS ((int32_t)offsetof(LoadedClass, is_object_class))
#define OFF_LC_CF_ACCESS    ((int32_t)(offsetof(LoadedClass, cf) + offsetof(ClassFile, access_flags)))

#define OFF_FR_STATE        ((int32_t)offsetof(CpFieldRes, state))
#define OFF_FR_IS_STATIC    ((int32_t)offsetof(CpFieldRes, is_static))
#define OFF_FR_KIND         ((int32_t)offsetof(CpFieldRes, kind))
#define OFF_FR_SLOT         ((int32_t)offsetof(CpFieldRes, slot))
#define OFF_FR_DECL         ((int32_t)offsetof(CpFieldRes, decl))

#define OFF_CR_LC           ((int32_t)offsetof(CpClassRes, lc))
#define OFF_CR_LDC_HANDLE   ((int32_t)offsetof(CpClassRes, ldc_handle))
#define OFF_CR_LDC_READY    ((int32_t)offsetof(CpClassRes, ldc_ready))
#define OFF_CR_SUB_RECV     ((int32_t)offsetof(CpClassRes, sub_recv))
#define OFF_CR_SUB_READY    ((int32_t)offsetof(CpClassRes, sub_ready))
#define OFF_CR_SUB_RESULT   ((int32_t)offsetof(CpClassRes, sub_result))

/* ===== 直接调用序列（native call/ret 链接）所需的偏移 ===== */
#define OFF_FRAME_LOCALS_CAP  ((int32_t)offsetof(Frame, locals_cap))
#define OFF_FRAME_METHOD      ((int32_t)offsetof(Frame, method))
#define OFF_FRAME_CLAZZ       ((int32_t)offsetof(Frame, clazz))
#define OFF_FRAME_OWNER       ((int32_t)offsetof(Frame, owner))
#define OFF_FRAME_CODE        ((int32_t)offsetof(Frame, code))
#define OFF_FRAME_CODE_LEN    ((int32_t)offsetof(Frame, code_len))
#define OFF_FRAME_CALLER_AT   ((int32_t)offsetof(Frame, caller_at))
#define OFF_FRAME_SYNC_HANDLE ((int32_t)offsetof(Frame, sync_handle))
#define OFF_FRAME_SYNC_CLASS  ((int32_t)offsetof(Frame, sync_class))
#define OFF_FRAME_IS_CLINIT   ((int32_t)offsetof(Frame, is_clinit))
#define OFF_FRAME_POOLED      ((int32_t)offsetof(Frame, pooled))

#define OFF_VM_FRAMES         ((int32_t)offsetof(Vm, frames))
#define OFF_VM_FRAME_COUNT    ((int32_t)offsetof(Vm, frame_count))
#define OFF_VM_FRAME_DEPTH    ((int32_t)offsetof(Vm, frame_depth))
#define OFF_VM_CUR_AT         ((int32_t)offsetof(Vm, cur_at))

#define OFF_FDS_LOCALS        ((int32_t)offsetof(FrameDepthSlots, locals))
#define OFF_FDS_STACK         ((int32_t)offsetof(FrameDepthSlots, stack))
#define OFF_FDS_LOCALS_CAP    ((int32_t)offsetof(FrameDepthSlots, locals_cap))
#define OFF_FDS_STACK_CAP     ((int32_t)offsetof(FrameDepthSlots, stack_cap))

#define OFF_MI_CODE           ((int32_t)offsetof(MethodInfo, code))
#define OFF_MI_CODE_LEN       ((int32_t)offsetof(MethodInfo, code_len))
#define OFF_MI_ACCESS         ((int32_t)offsetof(MethodInfo, access_flags))
#define OFF_MI_MAX_STACK      ((int32_t)offsetof(MethodInfo, max_stack))
#define OFF_MI_MAX_LOCALS     ((int32_t)offsetof(MethodInfo, max_locals))
#define OFF_MI_CSIT_STATE     ((int32_t)offsetof(MethodInfo, csit_state))
#define OFF_MI_CSIT_META      ((int32_t)offsetof(MethodInfo, csit_meta))
#define OFF_MI_TRIVIAL        ((int32_t)offsetof(MethodInfo, trivial_kind))
#define OFF_MI_TRIVIAL_SLOT   ((int32_t)offsetof(MethodInfo, trivial_slot))

#define OFF_CMR_STATE         ((int32_t)offsetof(CpMethodRes, state))
#define OFF_CMR_KIND          ((int32_t)offsetof(CpMethodRes, kind))
#define OFF_CMR_FAST_TAG      ((int32_t)offsetof(CpMethodRes, fast_tag))
#define OFF_CMR_IC_ENTRY      ((int32_t)offsetof(CpMethodRes, ic_entry))
#define OFF_CMR_IC_RECV       ((int32_t)offsetof(CpMethodRes, ic_recv))
#define OFF_CMR_IC_DECL       ((int32_t)offsetof(CpMethodRes, ic_decl))
#define OFF_CMR_IC_M          ((int32_t)offsetof(CpMethodRes, ic_m))
#define OFF_CMR_PIC           ((int32_t)offsetof(CpMethodRes, pic))
#define OFF_CMR_M             ((int32_t)offsetof(CpMethodRes, m))
#define OFF_CMR_DECL          ((int32_t)offsetof(CpMethodRes, decl))
#define OFF_CMR_LC            ((int32_t)offsetof(CpMethodRes, lc))
#define OFF_PIC_RECV          ((int32_t)offsetof(CpMethodPic, recv))
#define OFF_PIC_DECL          ((int32_t)offsetof(CpMethodPic, decl))
#define OFF_PIC_M             ((int32_t)offsetof(CpMethodPic, m))

#define OFF_LC_CF             ((int32_t)offsetof(LoadedClass, cf))
#define OFF_LC_IS_INET        ((int32_t)offsetof(LoadedClass, is_inet_class))
#define OFF_LC_IS_STRING      ((int32_t)offsetof(LoadedClass, is_string_class))
#define OFF_LC_INST_SLOT_READY ((int32_t)offsetof(LoadedClass, inst_slot_ready))
#define OFF_LC_INST_SLOT_COUNT ((int32_t)offsetof(LoadedClass, inst_slot_count))
#define OFF_LC_INST_SLOT_PROTO ((int32_t)offsetof(LoadedClass, inst_slot_proto))

/* 机器码按 24B 步进 frame_depth、按 sizeof(Frame) 步进 frames，此处锁死布局假设 */
_Static_assert(sizeof(FrameDepthSlots) == 24, "FrameDepthSlots size must be 24 bytes");
_Static_assert(offsetof(FrameDepthSlots, locals) == 0, "FrameDepthSlots.locals offset");
_Static_assert(offsetof(FrameDepthSlots, stack) == 8, "FrameDepthSlots.stack offset");
_Static_assert(offsetof(FrameDepthSlots, locals_cap) == 16, "FrameDepthSlots.locals_cap offset");
_Static_assert(offsetof(FrameDepthSlots, stack_cap) == 20, "FrameDepthSlots.stack_cap offset");

/* ===== x86_64 寄存器编号与角色约定（MS x64 ABI） =====
 * 常驻非易失寄存器（Callee-saved）：
 *   RBX = Vm *vm
 *   R12 = Frame *f
 *   R13 = Value *locals (f->locals)
 *   R14 = Value *stack  (f->stack)
 *   R15 = int64_t sp    (f->sp，保持零/符号一致的栈顶下标)
 *   RDI = int32_t stack_cap (f->stack_cap)
 *   RSI = int32_t backedge_budget (循环回边抢占预算)
 * 临时易失寄存器（Caller-saved）：
 *   RAX, RCX, RDX, R8, R9, R10, R11 及 XMM0, XMM1
 */
enum {
    R_RAX = 0, R_RCX = 1, R_RDX = 2, R_RBX = 3,
    R_RSP = 4, R_RBP = 5, R_RSI = 6, R_RDI = 7,
    R_R8  = 8, R_R9  = 9, R_R10 = 10, R_R11 = 11,
    R_R12 = 12, R_R13 = 13, R_R14 = 14, R_R15 = 15
};

/* x86 条件码（Jcc = 0x0F, 0x80 + CC_*） */
enum {
    CC_B  = 0x2, CC_AE = 0x3,
    CC_E  = 0x4, CC_NE = 0x5,
    CC_BE = 0x6, CC_A  = 0x7,
    CC_S  = 0x8, CC_NS = 0x9,
    CC_P  = 0xA, CC_NP = 0xB,
    CC_L  = 0xC, CC_GE = 0xD,
    CC_LE = 0xE, CC_G  = 0xF
};

/* 分支回填项：target_kind 区分跳向字节码 pc 还是内部共享出口桩 */
enum {
    FIX_BC_PC     = 0, /* 跳向字节码偏移 target_id 对应的原生入口 */
    FIX_EPILOGUE  = 1, /* 跳向函数统一尾声 */
    FIX_DEOPT     = 2, /* 跳向共享 deopt 出口（ecx = pc） */
    FIX_CONT_PC   = 3, /* 跳向共享抢占让步出口（ecx = target_pc） */
    FIX_STAY_STUB = 4  /* call 跳向方法级共享 stay-helper 调用桩 */
};

typedef struct {
    uint32_t patch_off;  /* rel32 所在的机器码字节偏移 */
    uint32_t target_id;  /* FIX_BC_PC 时为目标字节码 pc */
    uint8_t  kind;
} X64Fixup;

typedef struct {
    uint8_t  *data;
    uint32_t  len;
    uint32_t  cap;
    X64Fixup *fixups;
    uint32_t  fix_n;
    uint32_t  fix_cap;
    int       oom;
    /* 当前正在发射的方法的编译期栈深分析；NULL 或未覆盖的 pc 仍发运行期栈检查 */
    const int16_t *sdepth;
    uint32_t  sdepth_len;
    uint32_t  cur_pc;
    int32_t   smax;
    /* StackMapTable 验证得到的逐指令槽位类型；未验证方法为 NULL */
    const uint8_t *ltypes;
    const uint8_t *stypes;
    uint16_t  vmax_locals;
    uint16_t  vmax_stack;
    int       last_slot_reg;
    int32_t   last_stack_slot;
} X64Buf;

static void x64_init(X64Buf *b, uint32_t est_cap) {
    memset(b, 0, sizeof(*b));
    if (est_cap < 256u) est_cap = 256u;
    b->data = (uint8_t *)malloc(est_cap);
    if (!b->data) { b->oom = 1; return; }
    b->cap = est_cap;
}

static void x64_free(X64Buf *b) {
    free(b->data);
    free(b->fixups);
    memset(b, 0, sizeof(*b));
}

/* 丢弃自 len/fix_n 之后新发射的代码（调用点预算超限时整段回滚）。 */
static void x64_rollback(X64Buf *b, uint32_t len, uint32_t fix_n, int oom) {
    b->len = len;
    b->fix_n = fix_n;
    b->oom = oom;
}

static int x64_reserve(X64Buf *b, uint32_t extra) {
    if (b->oom) return 0;
    if (b->len + extra <= b->cap) return 1;
    uint32_t ncap = b->cap * 2u;
    while (ncap < b->len + extra) ncap *= 2u;
    uint8_t *nd = (uint8_t *)realloc(b->data, ncap);
    if (!nd) { b->oom = 1; return 0; }
    b->data = nd;
    b->cap = ncap;
    return 1;
}

static inline void emit_u8(X64Buf *b, uint8_t v) {
    if (!x64_reserve(b, 1)) return;
    b->data[b->len++] = v;
}

static inline void emit_u32(X64Buf *b, uint32_t v) {
    if (!x64_reserve(b, 4)) return;
    memcpy(b->data + b->len, &v, 4);
    b->len += 4;
}

static inline void emit_u64(X64Buf *b, uint64_t v) {
    if (!x64_reserve(b, 8)) return;
    memcpy(b->data + b->len, &v, 8);
    b->len += 8;
}

static inline void patch_i32(X64Buf *b, uint32_t off, int32_t rel) {
    if (b->oom || off + 4u > b->len) return;
    memcpy(b->data + off, &rel, 4);
}

static void add_fixup(X64Buf *b, uint8_t kind, uint32_t patch_off, uint32_t target_id) {
    if (b->oom) return;
    if (b->fix_n >= b->fix_cap) {
        uint32_t nc = b->fix_cap ? b->fix_cap * 2u : 64u;
        X64Fixup *nf = (X64Fixup *)realloc(b->fixups, nc * sizeof(X64Fixup));
        if (!nf) { b->oom = 1; return; }
        b->fixups = nf;
        b->fix_cap = nc;
    }
    b->fixups[b->fix_n].patch_off = patch_off;
    b->fixups[b->fix_n].target_id = target_id;
    b->fixups[b->fix_n].kind = kind;
    b->fix_n++;
}

/* REX 前缀发射：w=64位操作数, r=ModRM.reg 扩展, x=SIB.index 扩展, b_ext=ModRM.rm/SIB.base 扩展 */
static inline void emit_rex(X64Buf *b, int w, int r, int x, int b_ext, int force) {
    uint8_t rex = 0x40u | (w ? 8u : 0u) | ((r >= 8) ? 4u : 0u) |
                  ((x >= 8) ? 2u : 0u) | ((b_ext >= 8) ? 1u : 0u);
    if (rex != 0x40u || force) emit_u8(b, rex);
}

/* 发射寄存器到寄存器的 ModRM (mod=3) */
static inline void emit_modrm_rr(X64Buf *b, int reg, int rm) {
    emit_u8(b, (uint8_t)(0xC0u | ((reg & 7) << 3) | (rm & 7)));
}

/* 发射 [base + disp] 寻址的 ModRM (+ 必要的 SIB 0x24 + disp8/disp32)
 * 自动处理 RSP/R12 需要 SIB 以及 RBP/R13 零位移需要 disp8=0 的硬件规则。 */
static void emit_modrm_mem(X64Buf *b, int reg, int base, int32_t disp) {
    int rl = reg & 7;
    int bl = base & 7;
    int mod;
    if (disp == 0 && bl != 5) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    else mod = 2;

    emit_u8(b, (uint8_t)((mod << 6) | (rl << 3) | bl));
    if (bl == 4) emit_u8(b, 0x24u); /* SIB: scale=0, index=none(4), base=RSP/R12(4) */
    if (mod == 1) emit_u8(b, (uint8_t)(int8_t)disp);
    else if (mod == 2) emit_u32(b, (uint32_t)disp);
}

/* 发射 [base + index * (1 << scale_shift) + disp] 寻址（要求 index != RSP） */
static void emit_modrm_sib(X64Buf *b, int reg, int base, int index,
                           int scale_shift, int32_t disp) {
    int rl = reg & 7;
    int bl = base & 7;
    int il = index & 7;
    int mod;
    if (disp == 0 && bl != 5) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    else mod = 2;

    emit_u8(b, (uint8_t)((mod << 6) | (rl << 3) | 4));
    emit_u8(b, (uint8_t)(((scale_shift & 3) << 6) | (il << 3) | bl));
    if (mod == 1) emit_u8(b, (uint8_t)(int8_t)disp);
    else if (mod == 2) emit_u32(b, (uint32_t)disp);
}

/* ===== 基础 x86_64 指令封装 ===== */

static inline void emit_push(X64Buf *b, int r) {
    if (r >= 8) emit_u8(b, 0x41u);
    emit_u8(b, (uint8_t)(0x50u + (r & 7)));
}

static inline void emit_pop(X64Buf *b, int r) {
    if (r >= 8) emit_u8(b, 0x41u);
    emit_u8(b, (uint8_t)(0x58u + (r & 7)));
}

static inline void emit_mov_rr64(X64Buf *b, int dst, int src) {
    emit_rex(b, 1, src, 0, dst, 0);
    emit_u8(b, 0x89u);
    emit_modrm_rr(b, src, dst);
}

static inline void emit_mov_rr32(X64Buf *b, int dst, int src) {
    emit_rex(b, 0, src, 0, dst, 0);
    emit_u8(b, 0x89u);
    emit_modrm_rr(b, src, dst);
}

static inline void emit_mov_ri32(X64Buf *b, int dst, int32_t imm) {
    if (imm == 0) {
        emit_rex(b, 0, dst, 0, dst, 0);
        emit_u8(b, 0x31u); /* xor r32, r32 */
        emit_modrm_rr(b, dst, dst);
        return;
    }
    if (dst >= 8) emit_u8(b, 0x41u);
    emit_u8(b, (uint8_t)(0xB8u + (dst & 7)));
    emit_u32(b, (uint32_t)imm);
}

static inline void emit_mov_ri64(X64Buf *b, int dst, uint64_t imm) {
    if (imm <= 0x7FFFFFFFULL) {
        emit_mov_ri32(b, dst, (int32_t)imm);
        return;
    }
    emit_u8(b, (uint8_t)(0x48u | (dst >= 8 ? 1u : 0u)));
    emit_u8(b, (uint8_t)(0xB8u + (dst & 7)));
    emit_u64(b, imm);
}

static inline void emit_load64(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 1, dst, 0, base, 0);
    emit_u8(b, 0x8Bu);
    emit_modrm_mem(b, dst, base, disp);
}

static inline void emit_store64(X64Buf *b, int base, int32_t disp, int src) {
    emit_rex(b, 1, src, 0, base, 0);
    emit_u8(b, 0x89u);
    emit_modrm_mem(b, src, base, disp);
}

static inline void emit_load32(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 0, dst, 0, base, 0);
    emit_u8(b, 0x8Bu);
    emit_modrm_mem(b, dst, base, disp);
}

static inline void emit_load32_sxd(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 1, dst, 0, base, 0);
    emit_u8(b, 0x63u); /* movsxd r64, dword [base+disp] */
    emit_modrm_mem(b, dst, base, disp);
}

static inline void emit_movsxd_rr(X64Buf *b, int dst, int src) {
    emit_rex(b, 1, dst, 0, src, 0);
    emit_u8(b, 0x63u);
    emit_modrm_rr(b, dst, src);
}

static inline void emit_store32(X64Buf *b, int base, int32_t disp, int src) {
    emit_rex(b, 0, src, 0, base, 0);
    emit_u8(b, 0x89u);
    emit_modrm_mem(b, src, base, disp);
}

static inline void emit_store32_imm(X64Buf *b, int base, int32_t disp, int32_t imm) {
    emit_rex(b, 0, 0, 0, base, 0);
    emit_u8(b, 0xC7u);
    emit_modrm_mem(b, 0, base, disp);
    emit_u32(b, (uint32_t)imm);
}

static inline void emit_load_u8(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 0, dst, 0, base, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0xB6u); /* movzx r32, byte [base+disp] */
    emit_modrm_mem(b, dst, base, disp);
}

static inline void emit_store_u8_imm(X64Buf *b, int base, int32_t disp, uint8_t imm) {
    emit_rex(b, 0, 0, 0, base, 0);
    emit_u8(b, 0xC6u);
    emit_modrm_mem(b, 0, base, disp);
    emit_u8(b, imm);
}

static inline void emit_cmp_mem_u8(X64Buf *b, int base, int32_t disp, uint8_t imm) {
    emit_rex(b, 0, 0, 0, base, 0);
    emit_u8(b, 0x80u); /* cmp byte [base+disp], imm8 */
    emit_modrm_mem(b, 7, base, disp);
    emit_u8(b, imm);
}

static inline void emit_cmp_mem_i32(X64Buf *b, int base, int32_t disp, int32_t imm) {
    emit_rex(b, 0, 0, 0, base, 0);
    if (imm >= -128 && imm <= 127) {
        emit_u8(b, 0x83u);
        emit_modrm_mem(b, 7, base, disp);
        emit_u8(b, (uint8_t)(int8_t)imm);
    } else {
        emit_u8(b, 0x81u);
        emit_modrm_mem(b, 7, base, disp);
        emit_u32(b, (uint32_t)imm);
    }
}

/* 16 字节结构体拷贝：movups xmm, [base+disp] / movups [base+disp], xmm (xmm 仅用 0..1) */
static inline void emit_load_v128(X64Buf *b, int xmm, int base, int32_t disp) {
    emit_rex(b, 0, xmm, 0, base, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0x10u);
    emit_modrm_mem(b, xmm, base, disp);
}

static inline void emit_store_v128(X64Buf *b, int base, int32_t disp, int xmm) {
    emit_rex(b, 0, xmm, 0, base, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0x11u);
    emit_modrm_mem(b, xmm, base, disp);
}

static inline void emit_add_imm(X64Buf *b, int w64, int dst, int32_t imm) {
    if (imm == 0) return;
    emit_rex(b, w64, 0, 0, dst, 0);
    if (imm >= -128 && imm <= 127) {
        emit_u8(b, 0x83u);
        emit_modrm_rr(b, 0, dst);
        emit_u8(b, (uint8_t)(int8_t)imm);
    } else {
        emit_u8(b, 0x81u);
        emit_modrm_rr(b, 0, dst);
        emit_u32(b, (uint32_t)imm);
    }
}

static inline void emit_sub_imm(X64Buf *b, int w64, int dst, int32_t imm) {
    if (imm == 0) return;
    emit_rex(b, w64, 0, 0, dst, 0);
    if (imm >= -128 && imm <= 127) {
        emit_u8(b, 0x83u);
        emit_modrm_rr(b, 5, dst);
        emit_u8(b, (uint8_t)(int8_t)imm);
    } else {
        emit_u8(b, 0x81u);
        emit_modrm_rr(b, 5, dst);
        emit_u32(b, (uint32_t)imm);
    }
}

static inline void emit_shl_imm(X64Buf *b, int w64, int dst, uint8_t shift) {
    emit_rex(b, w64, 0, 0, dst, 0);
    emit_u8(b, 0xC1u);
    emit_modrm_rr(b, 4, dst);
    emit_u8(b, shift);
}

static inline void emit_shr_imm32(X64Buf *b, int dst, uint8_t shift) {    emit_rex(b, 0, 0, 0, dst, 0);
    emit_u8(b, 0xC1u);
    emit_modrm_rr(b, 5, dst);
    emit_u8(b, shift);
}

/* sar r32, imm8（算术右移，ishr 用） */
static inline void emit_sar_imm32(X64Buf *b, int dst, uint8_t shift) {
    emit_rex(b, 0, 0, 0, dst, 0);
    emit_u8(b, 0xC1u);
    emit_modrm_rr(b, 7, dst);
    emit_u8(b, shift);
}

/* 通用 reg op= rm（add=0x03, or=0x0B, and=0x23, sub=0x2B, xor=0x33, cmp=0x3B） */static inline void emit_alu_rr(X64Buf *b, int w64, uint8_t op_reg_rm, int dst, int src) {
    emit_rex(b, w64, dst, 0, src, 0);
    emit_u8(b, op_reg_rm);
    emit_modrm_rr(b, dst, src);
}

static inline void emit_cmp_mem_r32(X64Buf *b, int reg, int base, int32_t disp) {
    /* cmp reg32, dword [base+disp] -> 计算 reg - [mem] */
    emit_rex(b, 0, reg, 0, base, 0);
    emit_u8(b, 0x3Bu);
    emit_modrm_mem(b, reg, base, disp);
}

/* cmp byte [base + index * (1 << scale_shift)], al */
static inline void emit_cmp_mem8_sib_al(X64Buf *b, int base, int index, int scale_shift) {
    emit_rex(b, 0, 0, index, base, 0);
    emit_u8(b, 0x38u);
    emit_modrm_sib(b, 0, base, index, scale_shift, 0);
}

static inline void emit_test_rr(X64Buf *b, int w64, int a, int c) {
    emit_rex(b, w64, c, 0, a, 0);
    emit_u8(b, 0x85u);
    emit_modrm_rr(b, c, a);
}

static inline void emit_call_reg(X64Buf *b, int r) {
    if (r >= 8) emit_u8(b, 0x41u);
    emit_u8(b, 0xFFu);
    emit_modrm_rr(b, 2, r);
}

static inline void emit_jmp_reg(X64Buf *b, int r) {
    if (r >= 8) emit_u8(b, 0x41u);
    emit_u8(b, 0xFFu);
    emit_modrm_rr(b, 4, r);
}

/* 局部前向短/长跳转辅助：返回待回填 rel32 的偏移 */
static inline uint32_t emit_jcc_placeholder(X64Buf *b, uint8_t cc) {
    emit_u8(b, 0x0Fu);
    emit_u8(b, (uint8_t)(0x80u + cc));
    uint32_t p = b->len;
    emit_u32(b, 0);
    return p;
}

static inline uint32_t emit_jmp_placeholder(X64Buf *b) {
    emit_u8(b, 0xE9u);
    uint32_t p = b->len;
    emit_u32(b, 0);
    return p;
}

/* lea dst, [rip + disp32]；返回 disp32 字段偏移，发射表后回填 */
static inline uint32_t emit_lea_rip_placeholder(X64Buf *b, int dst) {
    uint8_t rex = (uint8_t)(0x48u | (dst >= 8 ? 0x04u : 0u));
    emit_u8(b, rex);
    emit_u8(b, 0x8Du);
    emit_u8(b, (uint8_t)(0x05u | ((dst & 7) << 3)));
    uint32_t p = b->len;
    emit_u32(b, 0);
    return p;
}

static inline void bind_here(X64Buf *b, uint32_t patch_off) {
    int32_t rel = (int32_t)(b->len - (patch_off + 4u));
    patch_i32(b, patch_off, rel);
}

static inline void emit_jcc_fix(X64Buf *b, uint8_t cc, uint8_t fix_kind, uint32_t target_id) {
    uint32_t p = emit_jcc_placeholder(b, cc);
    add_fixup(b, fix_kind, p, target_id);
}

static inline void emit_jmp_fix(X64Buf *b, uint8_t fix_kind, uint32_t target_id) {
    uint32_t p = emit_jmp_placeholder(b);
    add_fixup(b, fix_kind, p, target_id);
}

/* 跳转到当前指令 pc 的回退解释点：mov ecx, pc; mov edx, reason; jmp L_deopt */
static void emit_deopt_at_r(X64Buf *b, uint32_t pc, uint32_t reason) {
    emit_mov_ri32(b, R_RCX, (int32_t)pc);
    emit_mov_ri32(b, R_RDX, (int32_t)reason);
    emit_jmp_fix(b, FIX_DEOPT, 0);
}
static void emit_deopt_at(X64Buf *b, uint32_t pc) {
    emit_deopt_at_r(b, pc, CSIT_DEOPT_OPCODE);
}

/* 当条件 cc 成立时跳去当前 pc 的解释器回退分支 */
static void emit_jcc_deopt_r(X64Buf *b, uint8_t cc, uint32_t pc, uint32_t reason) {
    uint32_t skip = emit_jcc_placeholder(b, (uint8_t)(cc ^ 1u));
    emit_deopt_at_r(b, pc, reason);
    bind_here(b, skip);
}
static void emit_jcc_deopt(X64Buf *b, uint8_t cc, uint32_t pc) {
    emit_jcc_deopt_r(b, cc, pc, CSIT_DEOPT_OPCODE);
}

/* 计算 &f->stack[sp] 到 rax（不改变 r15） */
static void emit_lea64_sib(X64Buf *b, int dst, int base, int index, int scale_shift, int32_t disp) {
    emit_rex(b, 1, dst, index, base, 0);
    emit_u8(b, 0x8Du);
    emit_modrm_sib(b, dst, base, index, scale_shift, disp);
}

static inline void emit_lea64_disp(X64Buf *b, int dst, int base, int32_t disp);

static void emit_stack_slot_addr(X64Buf *b, int dst_reg, int32_t slot_delta) {
    /* 编译期栈深已知时直接以 r14 + 绝对槽偏移寻址（一条 LEA），否则用两条 LEA 算 16*sp。 */
    if (b->sdepth && b->cur_pc < b->sdepth_len && b->sdepth[b->cur_pc] >= 0) {
        int32_t abs_slot = (int32_t)b->sdepth[b->cur_pc] + slot_delta;
        emit_lea64_disp(b, dst_reg, R_R14, abs_slot * 16);
        b->last_slot_reg = dst_reg;
        b->last_stack_slot = abs_slot;
        return;
    }
    /* r14 + r15*16 + delta*16：缩放只能到 8，所以用两条 LEA 拼出 16（原来是 mov+shl+add+add） */
    emit_lea64_sib(b, dst_reg, R_R14, R_R15, 3, 0);
    emit_lea64_sib(b, dst_reg, dst_reg, R_R15, 3, slot_delta * 16);
    b->last_slot_reg = dst_reg;
    b->last_stack_slot = -1;
}

/* 编译期栈深已知且合法时，栈下溢/上溢由字节码验证与 max_stack 保证，可省去运行期检查 */
static inline int sdepth_at(const X64Buf *b, uint32_t pc) {
    if (!b->sdepth || pc >= b->sdepth_len) return -1;
    return (int)b->sdepth[pc];
}

/* 检查 sp >= need_pop */
static void emit_check_pop(X64Buf *b, int32_t need_pop, uint32_t pc) {
    int d = sdepth_at(b, pc);
    if (d >= need_pop) return;
    emit_rex(b, 0, 0, 0, R_R15, 0);
    emit_u8(b, 0x83u);
    emit_modrm_rr(b, 7, R_R15); /* cmp r15d, imm8 */
    emit_u8(b, (uint8_t)need_pop);
    emit_jcc_deopt_r(b, CC_L, pc, CSIT_DEOPT_STACK);
}

/* 检查 sp + need_push <= stack_cap (edi) */
static void emit_check_push1(X64Buf *b, uint32_t pc) {
    int d = sdepth_at(b, pc);
    if (d >= 0 && (b->smax <= 0 || d + 1 <= b->smax)) return;
    emit_alu_rr(b, 0, 0x3Bu, R_R15, R_RDI); /* cmp r15d, edi */
    emit_jcc_deopt_r(b, CC_GE, pc, CSIT_DEOPT_STACK);
}

static void emit_check_push2(X64Buf *b, uint32_t pc) {
    int d = sdepth_at(b, pc);
    if (d >= 0 && (b->smax <= 0 || d + 2 <= b->smax)) return;
    emit_mov_rr32(b, R_RAX, R_R15);
    emit_add_imm(b, 0, R_RAX, 2);
    emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDI); /* cmp eax, edi */
    emit_jcc_deopt_r(b, CC_G, pc, CSIT_DEOPT_STACK);
}

/* 压入单槽常量 (kind, u32/u64 payload) */
static void emit_push_const1(X64Buf *b, uint8_t kind, int32_t data32, uint32_t pc) {
    emit_check_push1(b, pc);
    emit_stack_slot_addr(b, R_RAX, 0);
    emit_store_u8_imm(b, R_RAX, 0, kind);
    emit_store32_imm(b, R_RAX, 8, data32);
    emit_add_imm(b, 0, R_R15, 1);
}

/* 压入双槽 64 位常量 (VAL_LONG / VAL_DOUBLE + VAL_TOP) */
static void emit_push_const2(X64Buf *b, uint8_t kind, uint64_t bits64, uint32_t pc) {
    emit_check_push2(b, pc);
    emit_stack_slot_addr(b, R_RAX, 0);
    emit_store_u8_imm(b, R_RAX, 0, kind);
    emit_mov_ri64(b, R_RDX, bits64);
    emit_store64(b, R_RAX, 8, R_RDX);
    emit_store_u8_imm(b, R_RAX, 16, VAL_TOP);
    emit_store32_imm(b, R_RAX, 24, 0);
    emit_add_imm(b, 0, R_R15, 2);
}

static inline void emit_imul_rr(X64Buf *b, int w64, int dst, int src);

/* 内联 heap_get(vm, edx)：成功将有效 Obj* 放入 rax，失败跳 deopt(pc)。破坏 rax, rcx, rdx。 */
static void emit_inline_heap_get(X64Buf *b, uint32_t pc) {
    emit_test_rr(b, 0, R_RDX, R_RDX);
    emit_jcc_deopt(b, CC_S, pc); /* edx < 0 */
    emit_cmp_mem_r32(b, R_RDX, R_RBX, OFF_VM_HEAP_USED);
    emit_jcc_deopt(b, CC_GE, pc); /* edx >= vm->heap_used（对象下标） */
    emit_load64(b, R_RAX, R_RBX, OFF_VM_HEAP_BASE);
    emit_mov_rr32(b, R_RDX, R_RDX);          /* 零扩展到 64 位 */
    emit_mov_ri32(b, R_RCX, (int32_t)sizeof(Obj));
    emit_imul_rr(b, 1, R_RDX, R_RCX);        /* byte_off = index * sizeof(Obj) */
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_RDX);  /* rax = heap_base + byte_off */
    emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_FREE);
    emit_jcc_deopt_r(b, CC_E, pc, CSIT_DEOPT_HEAP);
}

/* ===== 扩展发射辅助：整数 ALU / 移位 / 符号扩展访存 / 标量 SSE ===== */

static inline void emit_cmp_r_imm(X64Buf *b, int w64, int reg, int32_t imm) {
    emit_rex(b, w64, 0, 0, reg, 0);
    if (imm >= -128 && imm <= 127) {
        emit_u8(b, 0x83u);
        emit_modrm_rr(b, 7, reg);
        emit_u8(b, (uint8_t)(int8_t)imm);
    } else {
        emit_u8(b, 0x81u);
        emit_modrm_rr(b, 7, reg);
        emit_u32(b, (uint32_t)imm);
    }
}

static inline void emit_imul_rr(X64Buf *b, int w64, int dst, int src) {
    emit_rex(b, w64, dst, 0, src, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0xAFu);
    emit_modrm_rr(b, dst, src);
}

static inline void emit_neg_r(X64Buf *b, int w64, int r) {
    emit_rex(b, w64, 0, 0, r, 0);
    emit_u8(b, 0xF7u);
    emit_modrm_rr(b, 3, r);
}

static inline void emit_cdq(X64Buf *b) { emit_u8(b, 0x99u); }
static inline void emit_cqo(X64Buf *b) { emit_u8(b, 0x48u); emit_u8(b, 0x99u); }

static inline void emit_idiv_r(X64Buf *b, int w64, int r) {
    emit_rex(b, w64, 0, 0, r, 0);
    emit_u8(b, 0xF7u);
    emit_modrm_rr(b, 7, r);
}

/* 移位：ext 4=shl 5=shr 7=sar，计数取自 CL */
static inline void emit_shift_cl(X64Buf *b, int w64, int ext, int r) {
    emit_rex(b, w64, 0, 0, r, 0);
    emit_u8(b, 0xD3u);
    emit_modrm_rr(b, ext, r);
}

static inline void emit_add_mem_imm32(X64Buf *b, int base, int32_t disp, int32_t imm) {
    emit_rex(b, 0, 0, 0, base, 0);
    emit_u8(b, 0x83u);
    emit_modrm_mem(b, 0, base, disp);
    emit_u8(b, (uint8_t)(int8_t)imm);
}

static inline void emit_store_u8_reg(X64Buf *b, int base, int32_t disp, int src) {
    emit_rex(b, 0, src, 0, base, 0);
    emit_u8(b, 0x88u); /* mov r/m8, r8 */
    emit_modrm_mem(b, src, base, disp);
}

static inline void emit_lea_r32_disp(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 0, dst, 0, base, 0);
    emit_u8(b, 0x8Du);
    emit_modrm_mem(b, dst, base, disp);
}

/* lea r15d, [r15 + disp]：不破坏标志位（用于比较前弹栈） */
static inline void emit_lea_r15_add(X64Buf *b, int32_t disp) {
    emit_rex(b, 0, R_R15, 0, R_R15, 0);
    emit_u8(b, 0x8Du);
    emit_u8(b, 0x7Fu); /* mod=01 reg=7 rm=7 */
    emit_u8(b, (uint8_t)(int8_t)disp);
}

static inline void emit_setcc(X64Buf *b, uint8_t cc, int reg) {
    emit_rex(b, 0, 0, 0, reg, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, (uint8_t)(0x90u + cc));
    emit_modrm_rr(b, 0, reg);
}

static inline void emit_loadsx8(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 0, dst, 0, base, 0);
    emit_u8(b, 0x0Fu); emit_u8(b, 0xBEu);
    emit_modrm_mem(b, dst, base, disp);
}
static inline void emit_loadsx16(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 0, dst, 0, base, 0);
    emit_u8(b, 0x0Fu); emit_u8(b, 0xBFu);
    emit_modrm_mem(b, dst, base, disp);
}
static inline void emit_loadzx16(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 0, dst, 0, base, 0);
    emit_u8(b, 0x0Fu); emit_u8(b, 0xB7u);
    emit_modrm_mem(b, dst, base, disp);
}
static inline void emit_loadsx8_sib(X64Buf *b, int dst, int base, int index, int scale_shift) {
    emit_rex(b, 0, dst, index, base, 0);
    emit_u8(b, 0x0Fu); emit_u8(b, 0xBEu);
    emit_modrm_sib(b, dst, base, index, scale_shift, 0);
}
static inline void emit_loadsx16_sib(X64Buf *b, int dst, int base, int index, int scale_shift) {
    emit_rex(b, 0, dst, index, base, 0);
    emit_u8(b, 0x0Fu); emit_u8(b, 0xBFu);
    emit_modrm_sib(b, dst, base, index, scale_shift, 0);
}
static inline void emit_loadzx16_sib(X64Buf *b, int dst, int base, int index, int scale_shift) {
    emit_rex(b, 0, dst, index, base, 0);
    emit_u8(b, 0x0Fu); emit_u8(b, 0xB7u);
    emit_modrm_sib(b, dst, base, index, scale_shift, 0);
}
static inline void emit_load32_sib(X64Buf *b, int dst, int base, int index, int scale_shift) {
    emit_rex(b, 0, dst, index, base, 0);
    emit_u8(b, 0x8Bu);
    emit_modrm_sib(b, dst, base, index, scale_shift, 0);
}
static inline void emit_load64_sib(X64Buf *b, int dst, int base, int index, int scale_shift) {
    emit_rex(b, 1, dst, index, base, 0);
    emit_u8(b, 0x8Bu);
    emit_modrm_sib(b, dst, base, index, scale_shift, 0);
}
static inline void emit_store32_sib(X64Buf *b, int base, int index, int scale_shift, int src) {
    emit_rex(b, 0, src, index, base, 0);
    emit_u8(b, 0x89u);
    emit_modrm_sib(b, src, base, index, scale_shift, 0);
}
static inline void emit_store64_sib(X64Buf *b, int base, int index, int scale_shift, int src) {
    emit_rex(b, 1, src, index, base, 0);
    emit_u8(b, 0x89u);
    emit_modrm_sib(b, src, base, index, scale_shift, 0);
}

/* eax 内宽化：0=movsx eax,al 1=movzx eax,ax 2=movsx eax,ax */
static inline void emit_ext_eax(X64Buf *b, int kind) {
    emit_u8(b, 0x0Fu);
    if (kind == 0) { emit_u8(b, 0xBEu); emit_u8(b, 0xC0u); }
    else if (kind == 1) { emit_u8(b, 0xB7u); emit_u8(b, 0xC0u); }
    else { emit_u8(b, 0xBFu); emit_u8(b, 0xC0u); }
}

/* 标量 SSE 访存：[op xmm, [base+disp]]；prefix: F3=ss, F2=sd, 66=pd, 0=ps */
static inline void emit_sse_mem(X64Buf *b, uint8_t prefix, int w, uint8_t op,
                                int xmm, int base, int32_t disp) {
    if (prefix) emit_u8(b, prefix);
    emit_rex(b, w, xmm, 0, base, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, op);
    emit_modrm_mem(b, xmm, base, disp);
}

static inline void emit_sse_rr(X64Buf *b, uint8_t prefix, uint8_t op, int dst, int src) {
    if (prefix) emit_u8(b, prefix);
    emit_rex(b, 0, dst, 0, src, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, op);
    emit_modrm_rr(b, dst, src);
}

/* cvtsi2ss(F3)/cvtsi2sd(F2) xmm, [base+disp]（w=1 取 qword） */
static inline void emit_sse_cvtsi2f(X64Buf *b, uint8_t prefix, int w64, int xmm,
                                    int base, int32_t disp) {
    emit_sse_mem(b, prefix, w64, 0x2Au, xmm, base, disp);
}

/* cvttss2si(F3)/cvttsd2si(F2) dst, [base+disp]（w=1 结果 64 位） */
static inline void emit_sse_cvtt2si(X64Buf *b, uint8_t prefix, int w64, int dst,
                                    int base, int32_t disp) {
    if (prefix) emit_u8(b, prefix);
    emit_rex(b, w64, dst, 0, base, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0x2Cu);
    emit_modrm_mem(b, dst, base, disp);
}

/* 浮点宽度转换：F3=cvtss2sd, F2=cvtsd2ss，形式 xmm, [base+disp] */
static inline void emit_sse_cvt_width(X64Buf *b, uint8_t prefix, int xmm,
                                      int base, int32_t disp) {
    emit_sse_mem(b, prefix, 0, 0x5Au, xmm, base, disp);
}

/* 栈槽/本地槽 kind 必须等于 want，否则回退解释器。
   若 StackMapTable 类型检查已证明该槽静态类型就等于 want（且不是可能为 null 的 REF），
   运行期 kind 检查可删除。 */
static inline void emit_expect_kind(X64Buf *b, int base, int32_t disp,
                                    uint8_t want, uint32_t pc) {
    if (want != VAL_REF && b->sdepth && pc < b->sdepth_len && (disp & 15) == 0) {
        int32_t off = disp / 16;
        if (base == R_R13) {
            if (b->ltypes && off >= 0 && off < (int32_t)b->vmax_locals) {
                uint8_t t = b->ltypes[(size_t)pc * b->vmax_locals + (uint32_t)off];
                if (t == want) return;
            }
        } else if (b->stypes && base == b->last_slot_reg && b->last_stack_slot >= 0) {
            int32_t slot = b->last_stack_slot + off;
            if (slot >= 0 && slot < (int32_t)b->vmax_stack) {
                uint8_t t = b->stypes[(size_t)pc * b->vmax_stack + (uint32_t)slot];
                if (t == want) return;
            }
        }
    }
    emit_cmp_mem_u8(b, base, disp, want);
    emit_jcc_deopt_r(b, CC_NE, pc, CSIT_DEOPT_KIND);
}

/* 调用直接以返回值退出到调度层的辅助函数（return_*）：结果在 eax */
static inline void emit_call_exit_helper(X64Buf *b, const void *fn_ptr,
                                         int has_r8, uint64_t r8_imm) {
    emit_store32(b, R_R12, OFF_FRAME_SP, R_R15);
    emit_mov_rr64(b, R_RCX, R_RBX);
    emit_mov_rr64(b, R_RDX, R_R12);
    if (has_r8) emit_mov_ri64(b, R_R8, r8_imm);
    emit_mov_ri64(b, R_RAX, (uint64_t)(uintptr_t)fn_ptr);
    emit_call_reg(b, R_RAX);
    emit_jmp_fix(b, FIX_EPILOGUE, 0);
}

/* 无条件/条件字节码跳转（含向后跳转抢占预算扣减） */
static void emit_bc_uncond_jump(X64Buf *b, uint32_t at, uint32_t target_pc) {
    if (target_pc <= at) {
        emit_sub_imm(b, 0, R_RSI, 1);
        emit_jcc_fix(b, CC_G, FIX_BC_PC, target_pc);
        emit_mov_ri32(b, R_RCX, (int32_t)target_pc);
        emit_jmp_fix(b, FIX_CONT_PC, 0);
    } else {
        emit_jmp_fix(b, FIX_BC_PC, target_pc);
    }
}

static void emit_bc_cond_jump(X64Buf *b, uint8_t cc, uint32_t at, uint32_t target_pc) {
    if (target_pc <= at) {
        uint32_t not_taken = emit_jcc_placeholder(b, (uint8_t)(cc ^ 1u));
        emit_sub_imm(b, 0, R_RSI, 1);
        emit_jcc_fix(b, CC_G, FIX_BC_PC, target_pc);
        emit_mov_ri32(b, R_RCX, (int32_t)target_pc);
        emit_jmp_fix(b, FIX_CONT_PC, 0);
        bind_here(b, not_taken);
    } else {
        emit_jcc_fix(b, cc, FIX_BC_PC, target_pc);
    }
}

/* 同步 sp 并调用返回 CSIT_STAY(0) / 非0退出码 的 4 参数以内 MS ABI C 辅助函数。
   站点只准备 r8/r9 与函数指针（rax），调用序列、非零退出跳转和 sp 重载都由方法末尾
   的共享 out-of-line 桩完成（FIX_STAY_STUB 回填）。 */
static void emit_call_stay_helper(X64Buf *b, const void *fn_ptr,
                                  int has_r8, uint64_t r8_imm,
                                  int has_r9, uint64_t r9_imm) {
    if (has_r8) emit_mov_ri64(b, R_R8, r8_imm);
    if (has_r9) emit_mov_ri64(b, R_R9, r9_imm);
    emit_mov_ri64(b, R_RAX, (uint64_t)(uintptr_t)fn_ptr);
    emit_u8(b, 0xE8u);
    uint32_t p = b->len;
    emit_u32(b, 0);
    add_fixup(b, FIX_STAY_STUB, p, 0);
}

/* ===== 直接调用序列（native call/ret 链接）=====
 *
 * 基线存根路径每调用一次 Java 方法要经过两次 C ABI 往返：
 *   invoke* 存根（建帧 + 驱动子帧）→ 被调方机器码 → return 存根（退帧 + 结果入栈）
 * 而这里把「内联建帧 + call 被调方机器码入口 + 正常返回原地继续」编成一段连续机器码，
 * return 端也内联退帧后直接 ret 回调用点，从而消掉这两次 C 往返与调度层反弹。
 *
 * 语义不变的前提全部用机器码守卫检查，任一不满足就跳到 L_slow，
 * 由原来的 emit_call_stay_helper 走完整存根路径（未编译 / 已同步 / 需解释 / 类型不符）。
 * 关闭开关：CSG_CSIT_DIRECT=0 时不发射任何直呼序列。 */

static int g_csit_direct_on = -1;
static int g_csit_iret_on = -1;
static unsigned long g_csit_stat_direct_sites = 0;
static unsigned long g_csit_stat_inline_sites = 0;

/* 供统计行读取：已展开的零帧内联调用点数 */
unsigned long csit_stat_inline_sites(void) { return g_csit_stat_inline_sites; }

static int csit_iret_enabled(void) {
    if (g_csit_iret_on < 0) {
        const char *e = getenv("CSG_CSIT_IRET");
        g_csit_iret_on = (e && e[0] == '0') ? 0 : 1;
    }
    return g_csit_iret_on;
}

static int csit_direct_enabled(void) {
    if (g_csit_direct_on < 0) {
        const char *e = getenv("CSG_CSIT_DIRECT");
        g_csit_direct_on = (e && e[0] == '0') ? 0 : 1;
    }
    return g_csit_direct_on;
}

/* ===== 调用点直呼展开的代码预算 =====
 * 直呼序列（含字符串/VM 内建快路径、零帧内联、trivial 分派、建帧+call+恢复）
 * 每个调用点会展开 0.5~3KB 机器码。Spring 启动期有数万个调用点，全部展开会把
 * 原生代码从 ~57MB 推到 ~164MB，指令缓存与 TLB 压力抵消了直呼收益。
 * 这里给「单站点展开」和「单方法累计展开」各设一份预算，超限的站点整段回滚，
 * 只保留轻量的 emit_call_stay_helper 存根调用（语义完全不变）。
 *   CSG_CSIT_SITE_BUDGET   单站点展开字节上限（默认 8192，0=禁止展开）
 *   CSG_CSIT_METHOD_BUDGET 单方法累计展开字节上限（默认 32768，0=禁止展开）
 *   CSG_CSIT_METHOD_CAP    单方法总原生字节软上限，达到后不再展开后续站点（默认 32768，0=不限）
 */
static uint32_t csit_budget_parse(const char *e, uint32_t dflt) {
    if (!e || !e[0]) return dflt;
    char *end = NULL;
    unsigned long v = strtoul(e, &end, 10);
    if (end == e) return dflt;
    return (uint32_t)v;
}
static uint32_t csit_site_budget(void) {
    static uint32_t v;
    static int init = 0;
    if (!init) {
        const char *e = getenv("CSG_CSIT_SITE_BUDGET");
        v = csit_budget_parse(e, 8192u);
        init = 1;
    }
    return v;
}
static uint32_t csit_method_budget(void) {
    static uint32_t v;
    static int init = 0;
    if (!init) {
        const char *e = getenv("CSG_CSIT_METHOD_BUDGET");
        v = csit_budget_parse(e, 32768u);
        init = 1;
    }
    return v;
}
static uint32_t csit_method_cap(void) {
    static uint32_t v;
    static int init = 0;
    if (!init) {
        const char *e = getenv("CSG_CSIT_METHOD_CAP");
        v = csit_budget_parse(e, 32768u);
        init = 1;
    }
    return v;
}

/* 需要跳到 L_slow 的补丁位集合（发射完快路径后再统一回填）
   容量必须覆盖最坏情况：内联方法体最多 48 条指令，字段守卫去重后仍可能近 48 组，
   每组 4~5 条跳转；加上调用点的接收者/参数/帧容量守卫。溢出会导致守卫被静默丢弃。 */
#define CSIT_SLOW_JMPS_MAX 512
typedef struct {
    uint32_t off[CSIT_SLOW_JMPS_MAX];
    int n;
} CsitSlowJmps;

static inline void slow_jcc(X64Buf *b, CsitSlowJmps *s, uint8_t cc) {
    if (s->n >= CSIT_SLOW_JMPS_MAX) {
        fprintf(stderr, "csgv: internal error: CsitSlowJmps overflow\n");
        abort();
    }
    s->off[s->n++] = emit_jcc_placeholder(b, cc);
}

static inline void slow_jmp(X64Buf *b, CsitSlowJmps *s) {
    if (s->n >= CSIT_SLOW_JMPS_MAX) {
        fprintf(stderr, "csgv: internal error: CsitSlowJmps overflow\n");
        abort();
    }
    s->off[s->n++] = emit_jmp_placeholder(b);
}

/* 扩展发射原语 */
static inline void emit_imul_ri32(X64Buf *b, int dst, int32_t imm) {
    emit_rex(b, 1, dst, 0, dst, 0);
    emit_u8(b, 0x69u);
    emit_modrm_rr(b, dst, dst);
    emit_u32(b, (uint32_t)imm);
}

/* int 版 imul r32, r/m32, imm32（零帧内联用，避免把高位一起算进 64 位） */
static inline void emit_imul_ri32_32(X64Buf *b, int dst, int32_t imm) {
    emit_rex(b, 0, dst, 0, dst, 0);
    emit_u8(b, 0x69u);
    emit_modrm_rr(b, dst, dst);
    emit_u32(b, (uint32_t)imm);
}

/* imul r32, r/m32（0F AF /r） */
static inline void emit_imul_rr32(X64Buf *b, int dst, int src) {
    emit_rex(b, 0, dst, 0, src, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0xAFu);
    emit_modrm_rr(b, dst, src);
}

/* r32 与立即数的 and/or/xor：ext = 4(and) / 1(or) / 6(xor) */
static inline void emit_alu_ri32(X64Buf *b, int dst, int32_t imm, uint8_t ext) {
    emit_rex(b, 0, 0, 0, dst, 0);
    if (imm >= -128 && imm <= 127) {
        emit_u8(b, 0x83u);
        emit_modrm_rr(b, ext, dst);
        emit_u8(b, (uint8_t)(int8_t)imm);
    } else {
        emit_u8(b, 0x81u);
        emit_modrm_rr(b, ext, dst);
        emit_u32(b, (uint32_t)imm);
    }
}

static inline void emit_lea64_disp(X64Buf *b, int dst, int base, int32_t disp) {
    emit_rex(b, 1, dst, 0, base, 0);
    emit_u8(b, 0x8Du);
    emit_modrm_mem(b, dst, base, disp);
}

static inline void emit_mov_mem64_imm32(X64Buf *b, int base, int32_t disp, int32_t imm) {
    emit_rex(b, 1, 0, 0, base, 0);
    emit_u8(b, 0xC7u);
    emit_modrm_mem(b, 0, base, disp);
    emit_u32(b, (uint32_t)imm);
}

static inline void emit_movzx16_rr(X64Buf *b, int dst, int src) {
    emit_rex(b, 0, dst, 0, src, 0);
    emit_u8(b, 0x0Fu);
    emit_u8(b, 0xB7u);
    emit_modrm_rr(b, dst, src);
}

static inline void emit_test_eax_imm32(X64Buf *b, int32_t imm) {
    emit_u8(b, 0xA9u);
    emit_u32(b, (uint32_t)imm);
}

/* 内联 heap_get(vm, rdx) → rax = Obj*；失败跳 L_slow。破坏 rax/rcx/rdx。
   与 emit_inline_heap_get 等价，只是失败目标是调用点慢路径而非解释器 deopt。 */
static void emit_inline_heap_get_slow(X64Buf *b, CsitSlowJmps *s) {
    emit_test_rr(b, 0, R_RDX, R_RDX);
    slow_jcc(b, s, CC_S); /* handle < 0 */
    emit_cmp_mem_r32(b, R_RDX, R_RBX, OFF_VM_HEAP_USED);
    slow_jcc(b, s, CC_GE);
    emit_mov_rr32(b, R_RDX, R_RDX);
    emit_mov_ri32(b, R_RCX, (int32_t)sizeof(Obj));
    emit_imul_rr(b, 1, R_RDX, R_RCX);
    emit_load64(b, R_RAX, R_RBX, OFF_VM_HEAP_BASE);
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_RDX);
}

/* 从常量池方法引用解析实参槽数（与 mr->argc 一致），供尚未解析的调用点在编译期发射直呼序列。 */
int desc_arg_slots(const char *d);
static int csit_cp_argc(LoadedClass *owner, uint16_t idx) {
    if (!owner || idx == 0 || idx >= owner->cf.cp_count) return -1;
    const char *desc = NULL;
    if (!ref_full(&owner->cf, idx, &desc) || !desc) return -1;
    return desc_arg_slots(desc);
}

/* 该调用点是否可发射直呼序列（编译期即可判定的静态前提）。
 * 与存根快路径的条件保持一致，运行期变化的条件（类初始化、被调方是否已编译）由机器码守卫复查。 */
static int csit_can_direct(uint32_t op, CpMethodRes *mr, int argc_cp) {
    if (!csit_direct_enabled() || !mr) return 0;
    (void)op;
    /* 全部守卫（state/kind/target/类初始化/是否可直呼）都在运行期读 mr 字段检查；
       编译期只要求实参槽数已知，调用点不必在解析后重新编译即可走直呼。 */
    return argc_cp >= 0;
}

/* 编译期尽量填好字段解析缓存。字段解析只依赖常量池点名类，不依赖接收者；
   解析失败时仍返回槽指针，由机器码在运行期按 state 守卫，解释一次后即可走快路径。 */
static CpFieldRes *csit_prepare_field(Vm *vm, LoadedClass *owner, uint16_t idx, int want_static) {
    CpFieldRes *fr = cp_field_slot(owner, idx);
    if (!fr) return NULL;
    if (fr->state == 1) return fr;
    if (!vm || !vm->loader || !owner) return fr;
    const char *name = ref_name(&owner->cf, idx);
    const char *own = cf_ref_class_name(&owner->cf, idx);
    const char *desc = NULL;
    (void)ref_full(&owner->cf, idx, &desc);
    if (!name || !own) return fr;
    /* 编译期只解析已经加载的类，避免在 JIT 编译点提前 cl_load 打乱启动期类加载顺序。 */
    LoadedClass *lc = vm->loader->find_any(vm->loader, own);
    if (!lc) return fr;
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, lc, name, &decl, &fi) != 0 || !decl) return fr;
    int is_st = field_is_static(&decl->cf, fi);
    if ((want_static && !is_st) || (!want_static && is_st)) return fr;
    int slot = is_st ? field_static_slot(decl, fi) : field_instance_slot(vm, decl, fi);
    if (slot < 0) return fr;
    char kind = (desc && desc[0]) ? desc[0] : 'I';
    if ((!desc || !desc[0]) && fi >= 0 && (uint16_t)fi < decl->cf.fields_count) {
        const char *fd = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
        if (fd && fd[0]) kind = fd[0];
    }
    cp_field_fill(owner, idx, decl, slot, is_st, kind);
    return cp_field_slot(owner, idx);
}

static char csit_field_kind(LoadedClass *owner, uint16_t idx, const CpFieldRes *fr) {
    if (fr && fr->kind) return (char)fr->kind;
    const char *desc = NULL;
    if (owner && ref_full(&owner->cf, idx, &desc) && desc && desc[0]) return desc[0];
    return 0;
}

/* 内联建帧：入参 r8 = MethodInfo*，r9 = 声明类 LoadedClass*；成功时 rcx = 新帧指针。
   等价于 frame_begin_call + vm->frame_count++ 的快路径。 */
static void emit_inline_push_frame(X64Buf *b, int argc, int has_this,
                                   uint32_t at, CsitSlowJmps *s) {
    const int need = argc + (has_this ? 1 : 0);

    emit_load32(b, R_R11, R_RBX, OFF_VM_FRAME_COUNT);
    emit_cmp_r_imm(b, 0, R_R11, FRAME_CAP);
    slow_jcc(b, s, CC_AE);
    emit_load64(b, R_R10, R_RBX, OFF_VM_FRAME_DEPTH);
    emit_test_rr(b, 1, R_R10, R_R10);
    slow_jcc(b, s, CC_E);
    emit_mov_rr64(b, R_RCX, R_R11);
    emit_imul_ri32(b, R_RCX, (int32_t)sizeof(FrameDepthSlots));
    emit_alu_rr(b, 1, 0x03u, R_R10, R_RCX); /* r10 = &vm->frame_depth[frame_count] */
    /* 容量校验用被调方真实的 max_locals / max_stack（虚调用时 tm 是运行期值） */
    emit_loadzx16(b, R_RAX, R_R8, OFF_MI_MAX_LOCALS);
    emit_cmp_mem_r32(b, R_RAX, R_R10, OFF_FDS_LOCALS_CAP);
    slow_jcc(b, s, CC_G); /* max_locals > 复用缓冲容量 */
    emit_loadzx16(b, R_RDX, R_R8, OFF_MI_MAX_STACK);
    emit_cmp_mem_r32(b, R_RDX, R_R10, OFF_FDS_STACK_CAP);
    slow_jcc(b, s, CC_G);
    if (need > 0) {
        emit_cmp_r_imm(b, 0, R_R15, need); /* caller->sp >= need */
        slow_jcc(b, s, CC_L);
    }
    /* nf = vm->frames + frame_count * sizeof(Frame) */
    emit_mov_rr64(b, R_RCX, R_R11);
    emit_imul_ri32(b, R_RCX, (int32_t)sizeof(Frame));
    emit_alu_rr(b, 1, 0x03u, R_RCX, R_RBX);
    emit_add_imm(b, 1, R_RCX, OFF_VM_FRAMES);
    /* 槽位缓冲（按调用深度复用，只增不减） */
    emit_load64(b, R_RAX, R_R10, OFF_FDS_LOCALS);
    emit_store64(b, R_RCX, OFF_FRAME_LOCALS, R_RAX);
    emit_load32(b, R_RAX, R_R10, OFF_FDS_LOCALS_CAP);
    emit_store32(b, R_RCX, OFF_FRAME_LOCALS_CAP, R_RAX);
    emit_load64(b, R_RAX, R_R10, OFF_FDS_STACK);
    emit_store64(b, R_RCX, OFF_FRAME_STACK, R_RAX);
    emit_load32(b, R_RAX, R_R10, OFF_FDS_STACK_CAP);
    emit_store32(b, R_RCX, OFF_FRAME_STACK_CAP, R_RAX);
    emit_store32_imm(b, R_RCX, OFF_FRAME_POOLED, 1);
    emit_store32_imm(b, R_RCX, OFF_FRAME_SP, 0);
    /* 帧元信息 */
    emit_store64(b, R_RCX, OFF_FRAME_METHOD, R_R8);
    emit_lea64_disp(b, R_RAX, R_R9, OFF_LC_CF);
    emit_store64(b, R_RCX, OFF_FRAME_CLAZZ, R_RAX);
    emit_store64(b, R_RCX, OFF_FRAME_OWNER, R_R9);
    emit_load64(b, R_RAX, R_R8, OFF_MI_CODE);
    emit_store64(b, R_RCX, OFF_FRAME_CODE, R_RAX);
    emit_load32(b, R_RAX, R_R8, OFF_MI_CODE_LEN);
    emit_store32(b, R_RCX, OFF_FRAME_CODE_LEN, R_RAX);
    emit_store32_imm(b, R_RCX, OFF_FRAME_PC, 0);
    emit_store32_imm(b, R_RCX, OFF_FRAME_CALLER_AT, (int32_t)at);
    emit_store32_imm(b, R_RCX, OFF_FRAME_SYNC_HANDLE, -1);
    emit_mov_mem64_imm32(b, R_RCX, OFF_FRAME_SYNC_CLASS, 0);
    emit_store32_imm(b, R_RCX, OFF_FRAME_IS_CLINIT, 0);
    /* 实参下传 + 尾部局部变量清零 */
    if (need > 0) {
        emit_mov_rr64(b, R_RAX, R_R15);
        emit_sub_imm(b, 1, R_RAX, need);
        emit_shl_imm(b, 1, R_RAX, 4);
        emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14); /* rax = &caller->stack[sp-need] */
        emit_load64(b, R_R11, R_RCX, OFF_FRAME_LOCALS);
        for (int i = 0; i < need; i++) {
            emit_load64(b, R_RDX, R_RAX, i * 16);
            emit_store64(b, R_R11, i * 16, R_RDX);
            emit_load64(b, R_RDX, R_RAX, i * 16 + 8);
            emit_store64(b, R_R11, i * 16 + 8, R_RDX);
        }
        const int zero_n = 0;
        (void)zero_n;
        /* 尾部（max_locals - need）个槽清零：数量运行期计算（rcx 保持 = nf） */
        emit_loadzx16(b, R_RDX, R_R8, OFF_MI_MAX_LOCALS);
        emit_sub_imm(b, 0, R_RDX, need);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        uint32_t zskip = emit_jcc_placeholder(b, CC_LE);
        emit_lea64_disp(b, R_RAX, R_R11, need * 16);
        uint32_t loop_off = b->len;
        emit_mov_mem64_imm32(b, R_RAX, 0, 0);
        emit_mov_mem64_imm32(b, R_RAX, 8, 0);
        emit_add_imm(b, 1, R_RAX, 16);
        emit_sub_imm(b, 0, R_RDX, 1);
        uint32_t back = emit_jcc_placeholder(b, CC_NE);
        patch_i32(b, back, (int32_t)((int64_t)loop_off - ((int64_t)back + 4)));
        bind_here(b, zskip);
        emit_sub_imm(b, 1, R_R15, need); /* caller->sp -= need */
    }
}

/* 发射「call 被调方机器码入口 + 返回协议」。入参 rcx = 新帧指针，r8 = 被调方 MethodInfo*。
   返回需要回填到慢路径之后（即快路径正常出口）的 jmp 补丁位。 */
/* ===== 零帧内联：极小纯算术静态方法的调用点展开 =====
 * 适用面（全部编译期可判定）：静态方法、参数全是 int、无额外局部变量、
 * 控制流是一条直线、只含 iload_N / 常量 / iadd isub imul iand ior ixor / ireturn。
 * 发射方式：守卫通过后把参数读进寄存器、把方法体展开成算术指令、结果写回调用方操作数栈，
 * 全程不建帧、不 call、不进调度层。任一运行期守卫不成立就跳回原存根路径，语义不变。 */

typedef struct {
    int8_t kind;  /* 0=iload(v=局部号) 1=const(v=常量) 2=binop(v=opcode) 3=istore(v=局部号) */
    int32_t v;
} CsitInOp;

#define CSIT_INLINE_MAX_OPS   48
#define CSIT_INLINE_MAX_STACK 6
#define CSIT_INLINE_MAX_LOCALS 6

/* 返回展开指令条数；0=不作内联（空方法/不满足），-1=不可内联。
   is_static=1：静态方法，局部 k → pool[k]；
   is_static=0：实例方法，局部 0（this）固定别名到接收者寄存器 OBJ，局部 k>0 → pool[k-1]。
   fowner = 被调方方法所在类，用于解析方法体里的字段引用（要求字段就声明在它自己身上）。 */
static int csit_plan_inline_body(const MethodInfo *tm, int argc, int is_static,
                                 const LoadedClass *fowner, CsitInOp *ops,
                                 int max_ops, int *out_maxdepth) {
    if (!tm || !tm->code || tm->code_len == 0) return 0;
    if (tm->exception_count != 0) return -1;
    if (tm->trivial_kind > 0) return -1; /* 零帧微方法交给存根的 trivial 快路径 */
    if (tm->access_flags & (ACC_NATIVE | ACC_SYNCHRONIZED | ACC_ABSTRACT)) return -1;
    if (is_static != ((tm->access_flags & ACC_STATIC) ? 1 : 0)) return -1;
    const int mdl = (int)tm->max_locals;
    const int localcount = is_static ? mdl : mdl - 1; /* 需要寄存器承载的局部个数（实例方法不含 this） */
    if (mdl > CSIT_INLINE_MAX_LOCALS || mdl < argc) return -1;
    if (localcount < 0 || (!is_static && mdl < argc + 1)) return -1;
    const uint8_t *c = tm->code;
    uint32_t len = tm->code_len, pc = 0;
    int n = 0, depth = 0, maxdepth = 0;
    int mutated = 0;                    /* 已出现 putfield：其后不得再有可失败守卫 */
    int ast[CSIT_INLINE_MAX_STACK + 2]; /* 抽象栈：1=int 2=this 引用 */
    int anew = 0;
    while (pc < len) {
        uint8_t op = c[pc];
        if (op == 0x15 || (op >= 0x1a && op <= 0x1d)) { /* iload / iload_0..3 */
            int k = (op == 0x15) ? (int)c[pc + 1] : (int)(op - 0x1a);
            if (op == 0x15 && pc + 2u > len) return -1;
            if (k >= mdl || n >= max_ops) return -1;
            if (!is_static && k == 0) return -1; /* 把 this 当 int 读：不支持 */
            ops[n].kind = 0; ops[n].v = k; n++;
            ast[anew++] = 1;
            depth++; pc += (op == 0x15) ? 2u : 1u;
        } else if (op == 0x2a) { /* aload_0：只允许把接收者当作后续 getfield/putfield 的对象 */
            if (is_static || n >= max_ops || depth >= CSIT_INLINE_MAX_STACK) return -1;
            ops[n].kind = 4; ops[n].v = 0; n++;
            ast[anew++] = 2;
            depth++; pc += 1u;
        } else if (op == 0x36 || (op >= 0x3b && op <= 0x3e)) { /* istore / istore_0..3 */
            int k = (op == 0x36) ? (int)c[pc + 1] : (int)(op - 0x3b);
            if (op == 0x36 && pc + 2u > len) return -1;
            if (k >= mdl || n >= max_ops || depth < 1) return -1;
            if (!is_static && k == 0) return -1;
            ops[n].kind = 3; ops[n].v = k; n++;
            anew--;
            depth--; pc += (op == 0x36) ? 2u : 1u;
        } else if (op >= 0x02 && op <= 0x08) { /* iconst_m1 .. iconst_5 */
            if (n >= max_ops) return -1;
            ops[n].kind = 1; ops[n].v = (int32_t)op - 3; n++;
            ast[anew++] = 1;
            depth++; pc += 1u;
        } else if (op == 0x10) { /* bipush */
            if (n >= max_ops || pc + 2u > len) return -1;
            ops[n].kind = 1; ops[n].v = (int32_t)(int8_t)c[pc + 1]; n++;
            ast[anew++] = 1;
            depth++; pc += 2;
        } else if (op == 0x11) { /* sipush */
            if (n >= max_ops || pc + 3u > len) return -1;
            ops[n].kind = 1;
            ops[n].v = (int32_t)(int16_t)(((uint16_t)c[pc + 1] << 8) | (uint16_t)c[pc + 2]);
            n++; ast[anew++] = 1; depth++; pc += 3;
        } else if (op == 0xb4) { /* getfield：仅本类 int 实例字段，且必须排在所有 putfield 之前 */
            if (pc + 3u > len || n >= max_ops || depth < 1 || anew < 1) return -1;
            if (mutated || ast[anew - 1] != 2) return -1;
            uint16_t idx = (uint16_t)(((uint16_t)c[pc + 1] << 8) | (uint16_t)c[pc + 2]);
            CpFieldRes *fr = fowner ? cp_field_slot((LoadedClass *)fowner, idx) : NULL;
            if (!fr || fr->state != 1 || fr->is_static || fr->decl != fowner || fr->kind != 'I') return -1;
            ops[n].kind = 5; ops[n].v = (int32_t)idx; n++;
            ast[anew - 1] = 1; /* 引用被 int 取代（栈深不变） */
            pc += 3u;
        } else if (op == 0xb5) { /* putfield：仅本类 int 实例字段，值为 int */
            if (pc + 3u > len || n >= max_ops || depth < 2 || anew < 2) return -1;
            if (ast[anew - 1] != 1 || ast[anew - 2] != 2) return -1;
            uint16_t idx = (uint16_t)(((uint16_t)c[pc + 1] << 8) | (uint16_t)c[pc + 2]);
            CpFieldRes *fr = fowner ? cp_field_slot((LoadedClass *)fowner, idx) : NULL;
            if (!fr || fr->state != 1 || fr->is_static || fr->decl != fowner || fr->kind != 'I') return -1;
            ops[n].kind = 6; ops[n].v = (int32_t)idx; n++;
            anew -= 2;
            depth -= 2; mutated = 1;
            pc += 3u;
        } else if (op == 0x60 || op == 0x64 || op == 0x68 || op == 0x7e ||
                   op == 0x80 || op == 0x82) { /* iadd isub imul iand ior ixor */
            if (depth < 2 || n >= max_ops) return -1;
            ops[n].kind = 2; ops[n].v = (int32_t)op; n++;
            anew--; ast[anew - 1] = 1;
            depth--; pc += 1;
        } else if (op == 0x78 || op == 0x7a || op == 0x7c) { /* ishl ishr iushr：只支持常量移位量 */
            if (depth < 2 || n < 1 || n >= max_ops) return -1;
            if (ops[n - 1].kind != 1) return -1; /* 移位量必须是常量（否则要占用 ecx） */
            ops[n].kind = 2; ops[n].v = (int32_t)op; n++;
            anew--; ast[anew - 1] = 1;
            depth--; pc += 1;
        } else if (op == 0xac) { /* ireturn */
            pc += 1u;
            if (pc != len) return -1;
            break;
        } else {
            return -1;
        }
        if (depth > maxdepth) maxdepth = depth;
        if (depth > CSIT_INLINE_MAX_STACK) return -1;
    }
    if (pc != len || depth != 1) return -1;
    if (localcount + maxdepth > 6) return -1; /* 6 个 scratch 寄存器：局部 + 值栈（接收者另占一个） */
    *out_maxdepth = maxdepth;
    return n;
}

/* 6 个可自由分配的 scratch 寄存器（局部 + 值栈临时量）。接收者在实例方法里另占 R11。 */
static const int g_csit_inl_pool[6] = { R_RAX, R_RDX, R_RCX, R_R8, R_R9, R_R10 };

/* 字段解析缓存守卫：全部在方法体之前，保证方法体一旦开始执行就不会再失败。 */
static void emit_inline_field_guard(X64Buf *b, CsitSlowJmps *slow, const CpFieldRes *fr) {
    emit_mov_ri64(b, R_R8, (uint64_t)(uintptr_t)fr);
    emit_cmp_mem_u8(b, R_R8, OFF_FR_STATE, 1);
    slow_jcc(b, slow, CC_NE);
    emit_cmp_mem_u8(b, R_R8, OFF_FR_IS_STATIC, 0);
    slow_jcc(b, slow, CC_NE);
    emit_load64(b, R_R9, R_R8, OFF_FR_DECL);
    emit_test_rr(b, 1, R_R9, R_R9);
    slow_jcc(b, slow, CC_E);
    emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
    slow_jcc(b, slow, CC_NE);
}

/* 已通过全部守卫后，把 stack[sp+delta] 的引用位无检查地转成 Obj* 放进 dst。破坏 rax/rcx/rdx。 */
static void emit_inline_obj_from_slot(X64Buf *b, int dst, int32_t delta) {
    emit_mov_rr64(b, R_RAX, R_R15);
    if (delta != 0) emit_add_imm(b, 1, R_RAX, delta);
    emit_shl_imm(b, 1, R_RAX, 4);
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14); /* rax = &stack[sp+delta] */
    emit_load32(b, R_RDX, R_RAX, 8);        /* edx = 对象下标 */
    emit_mov_ri32(b, R_RCX, (int32_t)sizeof(Obj));
    emit_imul_rr(b, 1, R_RDX, R_RCX);
    emit_load64(b, R_RAX, R_RBX, OFF_VM_HEAP_BASE);
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_RDX); /* rax = 对象基址 */
    if (dst != R_RAX) emit_mov_rr64(b, dst, R_RAX);
}

/* 已判定可内联后发射整个调用点（守卫 + 展开 + 结果写回 + 慢路径存根）。
   静态方法（0xb8）与单态虚调用（0xb6，去虚拟化后一般内联）共用这一条路径。
   返回 1 表示已发射，调用方不必再发直呼/存根。 */
static int emit_inline_body_site(X64Buf *b, CpMethodRes *mr, uint8_t op, uint32_t pc,
                                 const void *fn, uint64_t packed) {
    const int is_static = (op == 0xb8u) ? 1 : 0;
    /* 虚调用必须按「当前单态缓存选中的实现」ic_m 展开，而不是 cp 项上缓存的 mr->m */
    const MethodInfo *tm = is_static ? mr->m : mr->ic_m;
    const int argc = mr->argc;
    (void)pc;
    if (!tm || argc < 0 || argc > 4) return 0;
    const int kind_exp = is_static ? 2 : (op == 0xb9u ? 3 : 0); /* 0xb9 单态接口调用与虚调用同构 */
    if (mr->kind != kind_exp) return 0;
    const LoadedClass *fowner = is_static ? mr->decl : mr->ic_decl;
    if (!fowner || (!is_static && !mr->ic_recv)) return 0;
    CsitInOp ops[CSIT_INLINE_MAX_OPS];
    CpFieldRes *frs[CSIT_INLINE_MAX_OPS];
    int maxdepth = 0;
    int n = csit_plan_inline_body(tm, argc, is_static, fowner, ops, CSIT_INLINE_MAX_OPS, &maxdepth);
    if (n <= 0) return 0;
    for (int i = 0; i < n; i++) { /* 字段先全部解析好，避免发射到一半才发现解析不了 */
        frs[i] = NULL;
        if (ops[i].kind == 5 || ops[i].kind == 6)
            frs[i] = cp_field_slot((LoadedClass *)fowner, (uint16_t)ops[i].v);
        if ((ops[i].kind == 5 || ops[i].kind == 6) && !frs[i]) return 0;
    }
    const int mdl = (int)tm->max_locals;
    const int localcount = is_static ? mdl : mdl - 1;
    const int *pool = g_csit_inl_pool;
    const int OBJ = R_R11;  /* 接收者 Obj*：局部 0 的别名 */
    const int ADDR = R_R11; /* 写回结果时的地址暂存（此时接收者已无用） */
    (void)maxdepth;
    CsitSlowJmps slow;
    slow.n = 0;

    /* ---------------- 守卫（全部先于方法体） ---------------- */
    emit_mov_ri64(b, R_R10, (uint64_t)(uintptr_t)mr);
    emit_cmp_mem_u8(b, R_R10, OFF_CMR_STATE, 1);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R10, OFF_CMR_KIND, (uint8_t)kind_exp);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R10, OFF_CMR_FAST_TAG, 0);
    slow_jcc(b, &slow, CC_NE);
    if (is_static) {
        emit_mov_ri64(b, R_R9, (uint64_t)(uintptr_t)mr->decl);
        emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_u8(b, R_R9, OFF_LC_IS_INET, 0);
        slow_jcc(b, &slow, CC_NE);
        if (argc > 0) {
            emit_cmp_r_imm(b, 0, R_R15, argc);
            slow_jcc(b, &slow, CC_L);
            for (int k = 0; k < argc; k++) { /* 实参槽必须是 int */
                emit_stack_slot_addr(b, ADDR, -(argc - k));
                emit_cmp_mem_u8(b, ADDR, 0, VAL_INT);
                slow_jcc(b, &slow, CC_NE);
            }
        }
    } else {
        /* 去虚拟化：接收者是 VAL_REF → 对象存活 → inst_class == ic_recv（ic_m/ic_decl 一致） */
        const int need = argc + 1;
        emit_cmp_r_imm(b, 0, R_R15, need);
        slow_jcc(b, &slow, CC_L);
        emit_mov_rr64(b, R_RAX, R_R15);
        emit_sub_imm(b, 1, R_RAX, need);
        emit_shl_imm(b, 1, R_RAX, 4);
        emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14); /* rax = &stack[sp-need] */
        emit_cmp_mem_u8(b, R_RAX, 0, VAL_REF);
        slow_jcc(b, &slow, CC_NE);
        for (int k = 0; k < argc; k++) { /* 实参槽必须是 int */
            emit_cmp_mem_u8(b, R_RAX, 16 * (k + 1), VAL_INT);
            slow_jcc(b, &slow, CC_NE);
        }
        emit_load32(b, R_RDX, R_RAX, 8);
        emit_inline_heap_get_slow(b, &slow); /* rax = Obj* */
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_INSTANCE);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_IS_FAKE, 0);
        slow_jcc(b, &slow, CC_NE);
        emit_load64(b, R_R9, R_RAX, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_R9, R_R9);
        slow_jcc(b, &slow, CC_E);
        /* 接收者类必须等于「编译期快照」的 ic_recv：ic_recv 是运行期可变的（PIC 轮转、
           同一 cp 项被多个调用点共享），拿它做运行期比较会让已内联的别的方法体被误用。 */
        emit_mov_ri64(b, R_RAX, (uint64_t)(uintptr_t)mr->ic_recv);
        emit_alu_rr(b, 1, 0x3Bu, R_R9, R_RAX); /* cmp r9, ic_recv(快照) */
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_u8(b, R_R9, OFF_LC_IS_INET, 0);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
        slow_jcc(b, &slow, CC_NE);
        emit_load64(b, R_R8, R_R10, OFF_CMR_IC_M);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, &slow, CC_E);
        /* 注意：内联直接展开被调方字节码，不依赖它自己是否已被编译（不需要 csit_state==1） */
    }
    {
        const CpFieldRes *last = NULL;
        for (int i = 0; i < n; i++) { /* 字段解析缓存守卫（相邻同字段去重） */
            if (ops[i].kind != 5 && ops[i].kind != 6) continue;
            if (frs[i] == last) continue;
            emit_inline_field_guard(b, &slow, frs[i]);
            last = frs[i];
        }
    }

    /* ---------------- 实参 → 局部寄存器 ---------------- */
    /* 先算接收者（要破坏 rcx/rdx），再逐个实参就地算地址后载入自身寄存器 */
    if (!is_static) emit_inline_obj_from_slot(b, OBJ, -(argc + 1));
    for (int k = 0; k < argc; k++) {
        const int r = pool[k];
        emit_mov_rr64(b, r, R_R15);
        emit_add_imm(b, 1, r, -(argc - k));
        emit_shl_imm(b, 1, r, 4);
        emit_alu_rr(b, 1, 0x03u, r, R_R14);
        emit_load32(b, r, r, 8);
    }

    /* ---------------- 展开方法体 ---------------- */
    /* 每层值栈记录所在寄存器 / 是否常量。局部与 this 走别名，临时量按层号取 pool。 */
    struct { int reg; int is_const; int32_t imm; } st[CSIT_INLINE_MAX_STACK + 2];
    int d = 0;
    for (int i = 0; i < n; i++) {
        const int k0 = ops[i].kind;
        if (k0 == 0) { /* iload k */
            st[d].reg = is_static ? pool[ops[i].v] : pool[ops[i].v - 1];
            st[d].is_const = 0;
            d++;
        } else if (k0 == 4) { /* aload_0（只会被 getfield/putfield 消费） */
            st[d].reg = OBJ;
            st[d].is_const = 0;
            d++;
        } else if (k0 == 1) { /* 常量 */
            st[d].reg = pool[localcount + d];
            st[d].is_const = 1;
            st[d].imm = ops[i].v;
            d++;
        } else if (k0 == 3) { /* istore k */
            const int lr = is_static ? pool[ops[i].v] : pool[ops[i].v - 1];
            if (st[d - 1].is_const) emit_mov_ri32(b, lr, st[d - 1].imm);
            else if (st[d - 1].reg != lr) emit_mov_rr32(b, lr, st[d - 1].reg);
            d--;
        } else if (k0 == 5) { /* getfield（引用层必定是 OBJ） */
            const CpFieldRes *fr = frs[i];
            const int32_t off = fr->slot * 8;
            const int dr = pool[localcount + (d - 1)];
            emit_load64(b, dr, OBJ, OFF_OBJ_SLOTS);
            emit_load32(b, dr, dr, off);
            st[d - 1].reg = dr;
            st[d - 1].is_const = 0;
        } else if (k0 == 6) { /* putfield（栈顶是 int 值，下面是 OBJ） */
            const CpFieldRes *fr = frs[i];
            const int32_t off = fr->slot * 8;
            const int vtmp = pool[localcount + (d - 1)];
            int vr;
            if (st[d - 1].is_const) {
                emit_mov_ri32(b, vtmp, st[d - 1].imm);
                vr = vtmp;
            } else {
                vr = st[d - 1].reg;
            }
            const int base = pool[localcount + (d - 2)]; /* 引用层不占池寄存器，这一格空闲 */
            emit_load64(b, base, OBJ, OFF_OBJ_SLOTS);
            emit_store32(b, base, off, vr);
            d -= 2;
        } else { /* 二元整数运算 */
            const uint8_t bop = (uint8_t)ops[i].v;
            const int slot = pool[localcount + (d - 2)];
            int r1;
            if (st[d - 2].is_const) {
                emit_mov_ri32(b, slot, st[d - 2].imm);
                r1 = slot;
            } else if (st[d - 2].reg != slot) {
                emit_mov_rr32(b, slot, st[d - 2].reg); /* 局部别名或占用他槽时先搬 */
                r1 = slot;
            } else {
                r1 = slot;
            }
            int r2 = st[d - 1].reg;
            if (st[d - 1].is_const) {
                const int32_t imm = st[d - 1].imm;
                const uint8_t sh = (uint8_t)(imm & 31);
                if (bop == 0x78) emit_shl_imm(b, 0, r1, sh);        /* ishl */
                else if (bop == 0x7a) emit_sar_imm32(b, r1, sh);    /* ishr */
                else if (bop == 0x7c) emit_shr_imm32(b, r1, sh);    /* iushr */
                else switch (bop) {
                case 0x60: emit_add_imm(b, 0, r1, imm); break;
                case 0x64: emit_sub_imm(b, 0, r1, imm); break;
                case 0x68: emit_imul_ri32_32(b, r1, imm); break;
                case 0x7e: emit_alu_ri32(b, r1, imm, 4); break; /* and */
                case 0x80: emit_alu_ri32(b, r1, imm, 1); break; /* or  */
                default:   emit_alu_ri32(b, r1, imm, 6); break; /* xor */
                }
            } else if (bop == 0x64) {
                emit_alu_rr(b, 0, 0x2Bu, r1, r2); /* sub r1, r2 */
            } else if (bop == 0x68) {
                emit_imul_rr32(b, r1, r2);
            } else {
                /* 0x03 add / 0x23 and / 0x0B or / 0x33 xor：reg=目标, r/m=源 */
                const uint8_t aop = (bop == 0x60) ? 0x03u
                                  : (bop == 0x7e) ? 0x23u
                                  : (bop == 0x80) ? 0x0Bu : 0x33u;
                emit_alu_rr(b, 0, aop, r1, r2);
            }
            st[d - 2].reg = r1;
            st[d - 2].is_const = 0;
            d--;
        }
    }

    /* 结果写回 stack[sp-argc]（静态） / stack[sp-argc-1]（实例），kind=VAL_INT */
    int res;
    if (st[0].is_const) {
        emit_mov_ri32(b, R_RAX, st[0].imm);
        res = R_RAX;
    } else {
        res = st[0].reg;
    }
    const int net = is_static ? (argc - 1) : argc; /* 净弹出槽数（-1 表示还需压入一个返回值槽） */
    emit_stack_slot_addr(b, ADDR, -argc - (is_static ? 0 : 1));
    emit_store32(b, ADDR, 8, res);
    emit_store_u8_imm(b, ADDR, 0, VAL_INT);
    if (net > 0) emit_sub_imm(b, 0, R_R15, net);
    else if (net < 0) emit_add_imm(b, 0, R_R15, -net);

    uint32_t fast_end = emit_jmp_placeholder(b);
    uint32_t slow_off = b->len;
    for (int si = 0; si < slow.n; si++)
        patch_i32(b, slow.off[si], (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
    emit_call_stay_helper(b, fn, 1, (uint64_t)(uintptr_t)mr, 1, packed);
    patch_i32(b, fast_end, (int32_t)((int64_t)b->len - ((int64_t)fast_end + 4)));
    g_csit_stat_inline_sites++;
    return 1;
}

/* ===== 零帧微方法（trivial_kind 1..14）在调用点内联 =====
 * 进入时全部常规守卫已通过：R_R8 = 目标 MethodInfo*，R_R11 = CpMethodRes*，
 * 实例/接口调用的接收者 Obj* 已在 R_R10（invokespecial getter 在此自行加载）。
 * 任一内部条件不满足就跳到 slow（原存根路径，语义不变）。返回成功后要跳过的
 * jmp 补丁位（调用方在存根之后回填）。 */
static inline void emit_triv_result_addr(X64Buf *b, int need, int reg) {
    emit_stack_slot_addr(b, reg, -need);
}
static inline void emit_triv_finish_sp(X64Buf *b, int need) {
    if (need == 0) emit_add_imm(b, 0, R_R15, 1);
    else if (need > 1) emit_sub_imm(b, 0, R_R15, need - 1);
}

static int csit_triv_kind_inlineable(int k) {
    return (k >= 1 && k <= 12) || k == 14;
}

/* 单种类 trivial 微方法内联：调用点编译期已知目标 MethodInfo* 及其 trivial_kind，
   运行期先守 R8 == 目标指针，再只展开该一种 kind 的代码（旧实现每站展开全部 12 种
   分派，约 0.6~0.9KB，是调用点代码膨胀的主要来源之一）。 */
static uint32_t emit_trivial_single(X64Buf *b, int k, uint8_t op, int argc, int need,
                                    CsitSlowJmps *slow, const MethodInfo *tm) {
    (void)argc;
    if (k == 1) {
        if (need > 0) emit_sub_imm(b, 0, R_R15, need);
    } else if (k >= 2 && k <= 9) {
        emit_triv_result_addr(b, need, R_R9);
        emit_store_u8_imm(b, R_R9, 0, VAL_NULL);
        emit_store32_imm(b, R_R9, 8, 0);
        if (k != 2) {
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32_imm(b, R_R9, 8, k - 4);
        }
        emit_triv_finish_sp(b, need);
    } else if (k == 14) {
        emit_triv_result_addr(b, need, R_R9);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_load32(b, R_RCX, R_R8, OFF_MI_TRIVIAL_SLOT);
        emit_store32(b, R_R9, 8, R_RCX);
        emit_triv_finish_sp(b, need);
    } else if (k == 12) {
        emit_triv_result_addr(b, need, R_R9);
        emit_load32(b, R_R11, R_R8, OFF_MI_TRIVIAL_SLOT);
        emit_test_rr(b, 0, R_R11, R_R11);
        slow_jcc(b, slow, CC_S);
        emit_cmp_r_imm(b, 0, R_R11, need);
        slow_jcc(b, slow, CC_GE);
        emit_mov_rr32(b, R_RDX, R_R11);
        emit_shl_imm(b, 1, R_RDX, 4);
        emit_alu_rr(b, 1, 0x03u, R_RDX, R_R9);
        emit_load64(b, R_RCX, R_RDX, 0);
        emit_store64(b, R_R9, 0, R_RCX);
        emit_load64(b, R_RCX, R_RDX, 8);
        emit_store64(b, R_R9, 8, R_RCX);
        emit_triv_finish_sp(b, need);
    } else if (k == 11) {
        /* 实例字段 setter：无标签 8 字节槽。值类型由 setter 字节码决定。 */
        if (op == 0xb7u || need != 2 || !tm || !tm->code || tm->code_len < 6) {
            slow_jmp(b, slow);
            return emit_jmp_placeholder(b);
        }
        emit_load32(b, R_R9, R_R8, OFF_MI_TRIVIAL_SLOT);
        emit_test_rr(b, 0, R_R9, R_R9);
        slow_jcc(b, slow, CC_S);
        emit_load32(b, R_RCX, R_R10, OFF_OBJ_SLOT_COUNT);
        emit_alu_rr(b, 0, 0x3Bu, R_R9, R_RCX);
        slow_jcc(b, slow, CC_GE);
        emit_load64(b, R_RCX, R_R10, OFF_OBJ_SLOTS);
        emit_test_rr(b, 1, R_RCX, R_RCX);
        slow_jcc(b, slow, CC_E);
        emit_mov_rr32(b, R_RDX, R_R9);
        emit_shl_imm(b, 1, R_RDX, 3);
        emit_alu_rr(b, 1, 0x03u, R_RDX, R_RCX); /* rdx = &slots[slot] */
        emit_stack_slot_addr(b, R_R9, -1);
        if (tm->code[1] == 0x2bu) { /* aload_1 */
            emit_load_u8(b, R_RAX, R_R9, 0);
            emit_cmp_r_imm(b, 0, R_RAX, VAL_NULL);
            uint32_t pf_null = emit_jcc_placeholder(b, CC_E);
            emit_cmp_r_imm(b, 0, R_RAX, VAL_REF);
            slow_jcc(b, slow, CC_NE);
            emit_load32(b, R_RAX, R_R9, 8);
            emit_store32(b, R_RDX, 0, R_RAX);
            uint32_t pf_done = emit_jmp_placeholder(b);
            bind_here(b, pf_null);
            emit_store32_imm(b, R_RDX, 0, (int32_t)INST_SLOT_NULL_REF);
            bind_here(b, pf_done);
        } else {
            emit_load_u8(b, R_RAX, R_R9, 0);
            emit_cmp_r_imm(b, 0, R_RAX, tm->code[1] == 0x23u ? VAL_FLOAT : VAL_INT);
            slow_jcc(b, slow, CC_NE);
            emit_load32(b, R_RAX, R_R9, 8);
            emit_store32(b, R_RDX, 0, R_RAX);
        }
        emit_sub_imm(b, 0, R_R15, 2);
    } else if (k == 10) {
        /* 实例字段 getter：按返回字节码把无标签槽还原成 Value。 */
        if (!tm || !tm->code || tm->code_len < 5) {
            slow_jmp(b, slow);
            return emit_jmp_placeholder(b);
        }
        if (op == 0xb7u) {
            emit_triv_result_addr(b, 1, R_R9);
            emit_cmp_mem_u8(b, R_R9, 0, VAL_REF);
            slow_jcc(b, slow, CC_NE);
            emit_load32(b, R_RDX, R_R9, 8);
            emit_inline_heap_get_slow(b, slow);
            emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_INSTANCE);
            slow_jcc(b, slow, CC_NE);
            emit_mov_rr64(b, R_R10, R_RAX);
        }
        emit_load32(b, R_R11, R_R8, OFF_MI_TRIVIAL_SLOT);
        emit_test_rr(b, 0, R_R11, R_R11);
        slow_jcc(b, slow, CC_S);
        emit_load32(b, R_RCX, R_R10, OFF_OBJ_SLOT_COUNT);
        emit_alu_rr(b, 0, 0x3Bu, R_R11, R_RCX);
        slow_jcc(b, slow, CC_GE);
        emit_load64(b, R_RCX, R_R10, OFF_OBJ_SLOTS);
        emit_test_rr(b, 1, R_RCX, R_RCX);
        slow_jcc(b, slow, CC_E);
        emit_mov_rr32(b, R_RDX, R_R11);
        emit_shl_imm(b, 1, R_RDX, 3);
        emit_alu_rr(b, 1, 0x03u, R_RDX, R_RCX); /* rdx = &slots[slot] */
        emit_triv_result_addr(b, 1, R_R9);
        {
            const uint8_t retop = tm->code[4];
            if (retop == 0xadu || retop == 0xafu) { /* lreturn / dreturn */
                emit_load64(b, R_RCX, R_RDX, 0);
                emit_store_u8_imm(b, R_R9, 0, retop == 0xadu ? VAL_LONG : VAL_DOUBLE);
                emit_store64(b, R_R9, 8, R_RCX);
                emit_store_u8_imm(b, R_R9, 16, VAL_TOP);
                emit_store32_imm(b, R_R9, 24, 0);
                emit_add_imm(b, 0, R_R15, 1);
            } else if (retop == 0xb0u) { /* areturn */
                emit_load32(b, R_RCX, R_RDX, 0);
                emit_cmp_r_imm(b, 0, R_RCX, (int32_t)INST_SLOT_NULL_REF);
                uint32_t gf_null = emit_jcc_placeholder(b, CC_E);
                emit_store_u8_imm(b, R_R9, 0, VAL_REF);
                emit_store32(b, R_R9, 8, R_RCX);
                uint32_t gf_done = emit_jmp_placeholder(b);
                bind_here(b, gf_null);
                emit_store_u8_imm(b, R_R9, 0, VAL_NULL);
                emit_store32_imm(b, R_R9, 8, 0);
                bind_here(b, gf_done);
            } else {
                emit_load32(b, R_RCX, R_RDX, 0);
                emit_store_u8_imm(b, R_R9, 0, retop == 0xaeu ? VAL_FLOAT : VAL_INT);
                emit_store32(b, R_R9, 8, R_RCX);
            }
        }
    } else {
        slow_jmp(b, slow);
    }
    return emit_jmp_placeholder(b);
}

/* ===== 轻量 trivial 调用点内联 =====
 * trivial 微方法（getter/setter/常量/参数转发）在调用点占绝大多数，但其目标已知后
 * 只需很短的守卫链。旧路径先走完整的直呼守卫（接收者/类初始化/PIC/建帧准备）再
 * 才轮到 trivial 展开，单站 ~1KB，很快吃光方法级预算后被整段回滚成 C 存根。
 * 这里单独发一条紧凑直路：只保留「res 解析结果 + 单态接收者 + 目标指针」守卫，
 * 命中即原地写回返回值，失败跳到紧随其后的共享 C 存根。返回成功跳转补丁位。 */
static uint32_t emit_trivial_fast_site(X64Buf *b, CpMethodRes *mr, uint8_t op,
                                       const MethodInfo *tm, int kind_exp, int argc) {
    if (!mr || !tm) return (uint32_t)-1;
    const int k = (int)tm->trivial_kind;
    if (!csit_triv_kind_inlineable(k)) return (uint32_t)-1;
    const int is_static = (op == 0xb8u);
    const int need = argc + (is_static ? 0 : 1);
    if (op == 0xb7u) return (uint32_t)-1;
    if (k == 10 && (is_static || argc != 0)) return (uint32_t)-1;
    if (k == 11 && (is_static || need != 2)) return (uint32_t)-1;
    if (k == 12 && tm->trivial_slot < 0) return (uint32_t)-1;
    CsitSlowJmps slow;
    slow.n = 0;

    emit_mov_ri64(b, R_R11, (uint64_t)(uintptr_t)mr);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_STATE, 1);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_KIND, (uint8_t)kind_exp);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_FAST_TAG, 0);
    slow_jcc(b, &slow, CC_NE);

    if (is_static) {
        /* 与 csit_rt_invokestatic 的 trivial 分支一致：声明类与解析类都必须已初始化 */
        emit_load64(b, R_R9, R_R11, OFF_CMR_LC);
        emit_test_rr(b, 1, R_R9, R_R9);
        slow_jcc(b, &slow, CC_E);
        emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
        slow_jcc(b, &slow, CC_NE);
        emit_load64(b, R_R9, R_R11, OFF_CMR_DECL);
        emit_test_rr(b, 1, R_R9, R_R9);
        slow_jcc(b, &slow, CC_E);
        emit_cmp_mem_u8(b, R_R9, OFF_LC_IS_INET, 0);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_r_imm(b, 0, R_R15, argc);
        slow_jcc(b, &slow, CC_L);
        emit_load64(b, R_R8, R_R11, OFF_CMR_M);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, &slow, CC_E);
        emit_mov_ri64(b, R_RDX, (uint64_t)(uintptr_t)tm);
        emit_alu_rr(b, 1, 0x3Bu, R_R8, R_RDX);
        slow_jcc(b, &slow, CC_NE);
    } else {
        const LoadedClass *recv_snap = mr->ic_recv;
        if (!recv_snap) return (uint32_t)-1;
        emit_cmp_r_imm(b, 0, R_R15, need);
        slow_jcc(b, &slow, CC_L);
        emit_mov_rr64(b, R_RAX, R_R15);
        emit_sub_imm(b, 1, R_RAX, need);
        emit_shl_imm(b, 1, R_RAX, 4);
        emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14);
        emit_cmp_mem_u8(b, R_RAX, 0, VAL_REF);
        slow_jcc(b, &slow, CC_NE);
        emit_load32(b, R_RDX, R_RAX, 8);
        emit_inline_heap_get_slow(b, &slow);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_INSTANCE);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_IS_FAKE, 0);
        slow_jcc(b, &slow, CC_NE);
        emit_mov_rr64(b, R_R10, R_RAX); /* 接收者 Obj*，供 trivial getter 使用 */
        emit_load64(b, R_R9, R_RAX, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_R9, R_R9);
        slow_jcc(b, &slow, CC_E);
        emit_mov_ri64(b, R_RDX, (uint64_t)(uintptr_t)recv_snap);
        emit_alu_rr(b, 1, 0x3Bu, R_R9, R_RDX);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_u8(b, R_R9, OFF_LC_IS_INET, 0);
        slow_jcc(b, &slow, CC_NE);
        emit_load64(b, R_R8, R_R11, OFF_CMR_IC_M);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, &slow, CC_E);
        emit_mov_ri64(b, R_RDX, (uint64_t)(uintptr_t)tm);
        emit_alu_rr(b, 1, 0x3Bu, R_R8, R_RDX);
        slow_jcc(b, &slow, CC_NE);
    }
    uint32_t done = emit_trivial_single(b, k, op, argc, need, &slow, tm);
    uint32_t slow_off = b->len;
    for (int i = 0; i < slow.n; i++)
        patch_i32(b, slow.off[i],
                  (int32_t)((int64_t)slow_off - ((int64_t)slow.off[i] + 4)));
    return done;
}

/* 识别高频静态内建（invokestatic fast_tag=2），在 CSIT 机器码内直接展开，
   避免每次调用都回 C 存根。返回 0=不处理，1=CHM.spread，2=CHM.tabAt，3=StringLatin1.canEncode。 */
static int csit_hot_static_kind_cp(const char *own, const char *name, const char *desc) {
    if (!own || !name || !desc) return 0;
    if (strcmp(own, "java/util/concurrent/ConcurrentHashMap") == 0) {
        if (strcmp(name, "spread") == 0 && strcmp(desc, "(I)I") == 0) return 1;
        if (strcmp(name, "tabAt") == 0 &&
            strcmp(desc,
                   "([Ljava/util/concurrent/ConcurrentHashMap$Node;I)Ljava/util/concurrent/ConcurrentHashMap$Node;") == 0)
            return 2;
    }
    if (strcmp(own, "java/lang/StringLatin1") == 0 &&
        strcmp(name, "canEncode") == 0 && strcmp(desc, "(I)Z") == 0) return 3;
    return 0;
}

static uint32_t emit_hot_static_site(X64Buf *b, CpMethodRes *mr, int hk, int argc) {
    CsitSlowJmps slow;
    slow.n = 0;
    /* 类初始化守卫（与 csit_rt_invokestatic 的 fast_tag=2 分支一致） */
    emit_mov_ri64(b, R_R10, (uint64_t)(uintptr_t)mr);
    emit_load64(b, R_R9, R_R10, OFF_CMR_LC);
    emit_test_rr(b, 1, R_R9, R_R9);
    slow_jcc(b, &slow, CC_E);
    emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
    slow_jcc(b, &slow, CC_NE);
    uint32_t succ = (uint32_t)-1;
    if (hk == 1 && argc == 1) {
        emit_triv_result_addr(b, 1, R_R9);
        emit_cmp_mem_u8(b, R_R9, 0, VAL_INT);
        slow_jcc(b, &slow, CC_NE);
        emit_load32(b, R_RAX, R_R9, 8);
        emit_mov_rr32(b, R_RCX, R_RAX);
        emit_shr_imm32(b, R_RCX, 16);
        emit_alu_rr(b, 0, 0x33u, R_RAX, R_RCX); /* xor eax, ecx */
        emit_alu_ri32(b, R_RAX, 0x7fffffff, 4); /* and eax, 0x7fffffff */
        emit_store32(b, R_R9, 8, R_RAX);
        succ = emit_jmp_placeholder(b);
    } else if (hk == 2 && argc == 2) {
        emit_stack_slot_addr(b, R_R9, -2); /* &stack[sp-2] */
        emit_cmp_mem_u8(b, R_R9, 0, VAL_REF);
        slow_jcc(b, &slow, CC_NE);
        emit_cmp_mem_u8(b, R_R9, 16, VAL_INT);
        slow_jcc(b, &slow, CC_NE);
        emit_load32(b, R_RDX, R_R9, 8);
        emit_inline_heap_get_slow(b, &slow);
        emit_load_u8(b, R_RCX, R_RAX, OFF_OBJ_KIND);
        emit_cmp_r_imm(b, 0, R_RCX, OBJ_REF_ARRAY);
        uint32_t k_ok1 = emit_jcc_placeholder(b, CC_E);
        emit_cmp_r_imm(b, 0, R_RCX, OBJ_STRING_ARRAY);
        slow_jcc(b, &slow, CC_NE);
        bind_here(b, k_ok1);
        emit_load32(b, R_R11, R_R9, 24); /* idx */
        emit_mov_ri32(b, R_RDX, -1);
        emit_test_rr(b, 0, R_R11, R_R11);
        uint32_t j_neg = emit_jcc_placeholder(b, CC_S);
        emit_cmp_mem_r32(b, R_R11, R_RAX, OFF_OBJ_LENGTH); /* cmp idx, length */
        uint32_t j_oob = emit_jcc_placeholder(b, CC_GE);
        emit_load64(b, R_RCX, R_RAX, OFF_OBJ_REFS);
        emit_test_rr(b, 1, R_RCX, R_RCX);
        uint32_t j_nullrefs = emit_jcc_placeholder(b, CC_E);
        emit_load32_sib(b, R_RDX, R_RCX, R_R11, 2);
        uint32_t j_loaded = emit_jmp_placeholder(b);
        bind_here(b, j_neg);
        bind_here(b, j_oob);
        bind_here(b, j_nullrefs);
        emit_mov_ri32(b, R_RDX, -1);
        bind_here(b, j_loaded);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        uint32_t j_nullval = emit_jcc_placeholder(b, CC_S);
        emit_store_u8_imm(b, R_R9, 0, VAL_REF);
        emit_store32(b, R_R9, 8, R_RDX);
        uint32_t j_wrote = emit_jmp_placeholder(b);
        bind_here(b, j_nullval);
        emit_store_u8_imm(b, R_R9, 0, VAL_NULL);
        emit_store32_imm(b, R_R9, 8, 0);
        bind_here(b, j_wrote);
        emit_sub_imm(b, 0, R_R15, 1);
        succ = emit_jmp_placeholder(b);
    } else if (hk == 3 && argc == 1) {
        emit_triv_result_addr(b, 1, R_R9);
        emit_cmp_mem_u8(b, R_R9, 0, VAL_INT);
        slow_jcc(b, &slow, CC_NE);
        emit_load32(b, R_RAX, R_R9, 8);
        emit_shr_imm32(b, R_RAX, 8);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        emit_setcc(b, CC_E, R_RCX);
        emit_alu_ri32(b, R_RCX, 0xff, 4);
        emit_store32(b, R_R9, 8, R_RCX);
        succ = emit_jmp_placeholder(b);
    }
    uint32_t slow_off = b->len;
    for (int i = 0; i < slow.n; i++)
        patch_i32(b, slow.off[i], (int32_t)((int64_t)slow_off - ((int64_t)slow.off[i] + 4)));
    return succ;
}

enum {
    SF_NONE = 0, SF_LENGTH, SF_ISEMPTY, SF_CODER, SF_ISLATIN1, SF_HASHCODE,
    SF_CHARAT, SF_EQUALS, SF_STARTSWITH1, SF_STARTSWITH2, SF_TOSTRING,
    SF_INDEXOF_STR, SF_INDEXOF_STR_FROM, SF_INDEXOF_CHAR, SF_INDEXOF_CHAR_FROM,
    SF_CONTAINS
};


/* 紧凑 OBJ_STRING 快路径入口守卫：需要 sp >= argc+1，接收者槽 VAL_REF 且 Obj.kind==OBJ_STRING。
   成功：R10 = 接收者 Obj*，R9 = &stack[sp-argc-1]，失败跳到 fall（随后的常规 direct 守卫）。 */
static int g_csit_str_vsi = -1, g_csit_str_csi = -1, g_csit_str_hsi = -1;

/* 接收者槽必须是 VAL_REF 且 Obj 合法：R10 = Obj*，R9 = &stack[sp-need]；
   失败跳 fall（紧邻的常规 direct 守卫）。 */
static void emit_str_recv_guard(X64Buf *b, int need, CsitSlowJmps *fall) {
    emit_cmp_r_imm(b, 0, R_R15, need);
    slow_jcc(b, fall, CC_L);
    emit_stack_slot_addr(b, R_R9, -need);
    emit_cmp_mem_u8(b, R_R9, 0, VAL_REF);
    slow_jcc(b, fall, CC_NE);
    emit_load32(b, R_RDX, R_R9, 8);
    emit_inline_heap_get_slow(b, fall);
    emit_mov_rr64(b, R_R10, R_RAX);
}


static void emit_real_str_guard_slots(X64Buf *b, int max_slot, CsitSlowJmps *fl) {
    emit_load64(b, R_R8, R_R10, OFF_OBJ_SLOTS);
    emit_test_rr(b, 1, R_R8, R_R8);
    slow_jcc(b, fl, CC_E);
    emit_load32(b, R_RAX, R_R10, OFF_OBJ_SLOT_COUNT);
    emit_cmp_r_imm(b, 0, R_RAX, max_slot + 1);
    slow_jcc(b, fl, CC_L);
}

/* R8 = slots；输出 RAX = coder，并检查取值 0/1。 */
static void emit_real_str_coder(X64Buf *b, int csi, CsitSlowJmps *fl) {
    emit_load32(b, R_RAX, R_R8, csi * 8);
    emit_cmp_r_imm(b, 0, R_RAX, 1);
    slow_jcc(b, fl, CC_A);
}

/* R8 = slots；读取 value byte[] 到 RAX（保持 R8/R10/R11）。 */
static void emit_real_str_value_arr(X64Buf *b, int vsi, CsitSlowJmps *fl) {
    emit_load32(b, R_RDX, R_R8, vsi * 8);
    emit_inline_heap_get_slow(b, fl);
    emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_BYTE_ARRAY);
    slow_jcc(b, fl, CC_NE);
}

/* 真实 OBJ_INSTANCE java/lang/String（无标签 8 字节实例槽）的一部分高频只读方法。
   进入时 R10=接收者 Obj*、R9=&stack[sp-need]；失败全部跳 fl。 */
static uint32_t emit_real_string_fast(X64Buf *b, int sfk, int argc, CsitSlowJmps *fl) {
    const int need = argc + 1;
    const int vsi = g_csit_str_vsi, csi = g_csit_str_csi, hsi = g_csit_str_hsi;
    if (sfk == SF_CODER || sfk == SF_ISLATIN1) {
        if (csi < 0) { slow_jmp(b, fl); return emit_jmp_placeholder(b); }
        emit_real_str_guard_slots(b, csi, fl);
        emit_real_str_coder(b, csi, fl);
        if (sfk == SF_ISLATIN1) {
            emit_test_rr(b, 0, R_RAX, R_RAX);
            emit_setcc(b, CC_E, R_RCX);
            emit_alu_ri32(b, R_RCX, 0xff, 4);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RCX);
        } else {
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RAX);
        }
        return emit_jmp_placeholder(b);
    }
    if (sfk == SF_HASHCODE) {
        if (hsi < 0) { slow_jmp(b, fl); return emit_jmp_placeholder(b); }
        emit_real_str_guard_slots(b, hsi, fl);
        emit_load32(b, R_RAX, R_R8, hsi * 8);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_E);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RAX);
        return emit_jmp_placeholder(b);
    }
    if (sfk == SF_LENGTH || sfk == SF_ISEMPTY) {
        if (vsi < 0 || csi < 0) { slow_jmp(b, fl); return emit_jmp_placeholder(b); }
        const int mx = vsi > csi ? vsi : csi;
        emit_real_str_guard_slots(b, mx, fl);
        emit_real_str_coder(b, csi, fl);
        emit_mov_rr32(b, R_R10, R_RAX); /* 保存 coder，R10 不再需要接收者 Obj* */
        emit_real_str_value_arr(b, vsi, fl);
        emit_load32(b, R_RCX, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, fl, CC_S);
        emit_test_rr(b, 0, R_R10, R_R10);
        uint32_t j_c0 = emit_jcc_placeholder(b, CC_E);
        emit_shr_imm32(b, R_RCX, 1);
        bind_here(b, j_c0);
        if (sfk == SF_LENGTH) {
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RCX);
        } else {
            emit_test_rr(b, 0, R_RCX, R_RCX);
            emit_setcc(b, CC_E, R_RCX);
            emit_alu_ri32(b, R_RCX, 0xff, 4);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RCX);
        }
        return emit_jmp_placeholder(b);
    }
    if (sfk == SF_CHARAT) {
        if (vsi < 0 || csi < 0) { slow_jmp(b, fl); return emit_jmp_placeholder(b); }
        emit_cmp_mem_u8(b, R_R9, 16, VAL_INT);
        slow_jcc(b, fl, CC_NE);
        const int mx = vsi > csi ? vsi : csi;
        emit_real_str_guard_slots(b, mx, fl);
        emit_real_str_coder(b, csi, fl);
        emit_real_str_value_arr(b, vsi, fl);
        emit_load64(b, R_R11, R_RAX, OFF_OBJ_INTS);
        emit_load32(b, R_RCX, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, fl, CC_S);
        emit_load32(b, R_RDX, R_R9, 24);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        slow_jcc(b, fl, CC_S);
        emit_load32(b, R_R10, R_R8, csi * 8);
        emit_test_rr(b, 0, R_R10, R_R10);
        uint32_t j_lat1 = emit_jcc_placeholder(b, CC_E);
        /* UTF16: byte[] 每字符两字节 */
        emit_shr_imm32(b, R_RCX, 1);
        emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_RCX);
        slow_jcc(b, fl, CC_GE);
        emit_mov_rr32(b, R_R8, R_RDX);
        emit_shl_imm(b, 1, R_R8, 1);
        emit_mov_rr32(b, R_RCX, R_R8);
        emit_shl_imm(b, 1, R_RCX, 2);
        emit_alu_rr(b, 1, 0x03u, R_RCX, R_R11);
        emit_load32(b, R_RAX, R_RCX, 0);
        emit_alu_ri32(b, R_RAX, 0xff, 4);
        emit_load32(b, R_RDX, R_RCX, 4);
        emit_alu_ri32(b, R_RDX, 0xff, 4);
        emit_shl_imm(b, 0, R_RDX, 8);
        emit_alu_rr(b, 0, 0x0Bu, R_RAX, R_RDX);
        uint32_t j_char_done = emit_jmp_placeholder(b);
        bind_here(b, j_lat1);
        /* Latin1: byte[] 每字符一字节 */
        emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_RCX);
        slow_jcc(b, fl, CC_GE);
        emit_load32_sib(b, R_RAX, R_R11, R_RDX, 2);
        emit_alu_ri32(b, R_RAX, 0xff, 4);
        bind_here(b, j_char_done);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RAX);
        emit_sub_imm(b, 0, R_R15, need - 1);
        return emit_jmp_placeholder(b);
    }
    if (sfk == SF_EQUALS) {
        if (vsi < 0 || csi < 0) { slow_jmp(b, fl); return emit_jmp_placeholder(b); }
        emit_cmp_mem_u8(b, R_R9, 16, VAL_REF);
        slow_jcc(b, fl, CC_NE);
        emit_load32(b, R_RCX, R_R9, 8);
        emit_load32(b, R_RDX, R_R9, 24);
        emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_RDX);
        uint32_t j_same = emit_jcc_placeholder(b, CC_E);
        emit_inline_heap_get_slow(b, fl);
        emit_mov_rr64(b, R_R11, R_RAX); /* 参数 Obj* */
        const int mx = vsi > csi ? vsi : csi;
        emit_real_str_guard_slots(b, mx, fl);
        emit_real_str_coder(b, csi, fl);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_NE); /* 接收者 UTF16 走存根 */
        emit_real_str_value_arr(b, vsi, fl);
        emit_load64(b, R_R8, R_RAX, OFF_OBJ_INTS);
        emit_load32(b, R_R10, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_R10, R_R10);
        slow_jcc(b, fl, CC_S);
        emit_load_u8(b, R_RAX, R_R11, OFF_OBJ_KIND);
        emit_cmp_r_imm(b, 0, R_RAX, OBJ_INSTANCE);
        uint32_t j_arg_real = emit_jcc_placeholder(b, CC_E);
        emit_cmp_r_imm(b, 0, R_RAX, OBJ_STRING);
        slow_jcc(b, fl, CC_NE);
        /* 参数：紧凑 ASCII */
        emit_load_u8(b, R_RAX, R_R11, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RCX, R_R11, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, fl, CC_S);
        emit_load64(b, R_R11, R_R11, OFF_OBJ_TEXT);
        emit_test_rr(b, 1, R_R11, R_R11);
        slow_jcc(b, fl, CC_E);
        emit_mov_ri32(b, R_R9, 1);
        uint32_t j_arg_done = emit_jmp_placeholder(b);
        bind_here(b, j_arg_real);
        /* 参数：真实 String（Latin1） */
        emit_load64(b, R_RDX, R_R11, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_RDX, R_RDX);
        slow_jcc(b, fl, CC_E);
        emit_cmp_mem_u8(b, R_RDX, OFF_LC_IS_STRING, 1);
        slow_jcc(b, fl, CC_NE);
        emit_load64(b, R_RDX, R_R11, OFF_OBJ_SLOTS);
        emit_test_rr(b, 1, R_RDX, R_RDX);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RAX, R_R11, OFF_OBJ_SLOT_COUNT);
        emit_cmp_r_imm(b, 0, R_RAX, mx + 1);
        slow_jcc(b, fl, CC_L);
        emit_load32(b, R_RAX, R_RDX, csi * 8);
        emit_cmp_r_imm(b, 0, R_RAX, 1);
        slow_jcc(b, fl, CC_A);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_NE);
        emit_load32(b, R_RDX, R_RDX, vsi * 8);
        emit_inline_heap_get_slow(b, fl);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_BYTE_ARRAY);
        slow_jcc(b, fl, CC_NE);
        emit_load64(b, R_R11, R_RAX, OFF_OBJ_INTS);
        emit_test_rr(b, 1, R_R11, R_R11);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RCX, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, fl, CC_S);
        emit_mov_ri32(b, R_R9, 4);
        uint32_t arg_done = b->len;
        patch_i32(b, j_arg_done, (int32_t)((int64_t)arg_done - ((int64_t)j_arg_done + 4)));
        emit_alu_rr(b, 0, 0x3Bu, R_R10, R_RCX);
        uint32_t j_neq = emit_jcc_placeholder(b, CC_NE);
        emit_test_rr(b, 0, R_R10, R_R10);
        uint32_t j_empty = emit_jcc_placeholder(b, CC_E);
        emit_cmp_r_imm(b, 0, R_R9, 4);
        uint32_t j_to_comp = emit_jcc_placeholder(b, CC_NE);
        uint32_t loop1 = b->len;
        emit_load32(b, R_RAX, R_R8, 0);
        emit_alu_ri32(b, R_RAX, 0xff, 4);
        emit_load32(b, R_RDX, R_R11, 0);
        emit_alu_ri32(b, R_RDX, 0xff, 4);
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDX);
        uint32_t j_diff1 = emit_jcc_placeholder(b, CC_NE);
        emit_add_imm(b, 1, R_R8, 4);
        emit_add_imm(b, 1, R_R11, 4);
        emit_sub_imm(b, 0, R_R10, 1);
        uint32_t back1 = emit_jcc_placeholder(b, CC_NE);
        patch_i32(b, back1, (int32_t)((int64_t)loop1 - ((int64_t)back1 + 4)));
        uint32_t j_true1 = emit_jmp_placeholder(b);
        bind_here(b, j_to_comp);
        uint32_t loop2 = b->len;
        emit_load32(b, R_RAX, R_R8, 0);
        emit_alu_ri32(b, R_RAX, 0xff, 4);
        emit_load_u8(b, R_RDX, R_R11, 0);
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDX);
        uint32_t j_diff2 = emit_jcc_placeholder(b, CC_NE);
        emit_add_imm(b, 1, R_R8, 4);
        emit_add_imm(b, 1, R_R11, 1);
        emit_sub_imm(b, 0, R_R10, 1);
        uint32_t back2 = emit_jcc_placeholder(b, CC_NE);
        patch_i32(b, back2, (int32_t)((int64_t)loop2 - ((int64_t)back2 + 4)));
        uint32_t true_off = b->len;
        patch_i32(b, j_same, (int32_t)((int64_t)true_off - ((int64_t)j_same + 4)));
        patch_i32(b, j_empty, (int32_t)((int64_t)true_off - ((int64_t)j_empty + 4)));
        patch_i32(b, j_true1, (int32_t)((int64_t)true_off - ((int64_t)j_true1 + 4)));
        emit_mov_ri32(b, R_RCX, 1);
        uint32_t j_wfalse = emit_jmp_placeholder(b);
        uint32_t false_off = b->len;
        patch_i32(b, j_neq, (int32_t)((int64_t)false_off - ((int64_t)j_neq + 4)));
        patch_i32(b, j_diff1, (int32_t)((int64_t)false_off - ((int64_t)j_diff1 + 4)));
        patch_i32(b, j_diff2, (int32_t)((int64_t)false_off - ((int64_t)j_diff2 + 4)));
        emit_mov_ri32(b, R_RCX, 0);
        uint32_t write_off = b->len;
        patch_i32(b, j_wfalse, (int32_t)((int64_t)write_off - ((int64_t)j_wfalse + 4)));
        emit_stack_slot_addr(b, R_R9, -need);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
        emit_sub_imm(b, 0, R_R15, need - 1);
        return emit_jmp_placeholder(b);
    }
    if (sfk == SF_STARTSWITH1 || sfk == SF_STARTSWITH2) {
        if (vsi < 0 || csi < 0) { slow_jmp(b, fl); return emit_jmp_placeholder(b); }
        const int mx = vsi > csi ? vsi : csi;
        const int has_off = (sfk == SF_STARTSWITH2);
        /* arg 必须是引用槽 */
        emit_cmp_mem_u8(b, R_R9, 16, VAL_REF);
        slow_jcc(b, fl, CC_NE);
        if (has_off) {
            emit_cmp_mem_u8(b, R_R9, 32, VAL_INT);
            slow_jcc(b, fl, CC_NE);
        }
        /* 接收者：真实 String，仅 Latin1(coder=0) 走机器码，UTF16 回退存根 */
        emit_load64(b, R_R8, R_R10, OFF_OBJ_SLOTS);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RAX, R_R10, OFF_OBJ_SLOT_COUNT);
        emit_cmp_r_imm(b, 0, R_RAX, mx + 1);
        slow_jcc(b, fl, CC_L);
        emit_load32(b, R_RAX, R_R8, csi * 8);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_NE);
        emit_load32(b, R_RDX, R_R8, vsi * 8);
        emit_inline_heap_get_slow(b, fl);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_BYTE_ARRAY);
        slow_jcc(b, fl, CC_NE);
        emit_load64(b, R_R8, R_RAX, OFF_OBJ_INTS);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RCX, R_RAX, OFF_OBJ_LENGTH); /* 接收者字符数（Latin1 每字节一字符） */
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, fl, CC_S);
        emit_mov_rr32(b, R_R10, R_RCX); /* R10 保存接收者长度，跨 arg heap_get 不丢 */
        /* 参数对象 */
        emit_load32(b, R_RDX, R_R9, 24);
        emit_inline_heap_get_slow(b, fl);
        emit_mov_rr64(b, R_R11, R_RAX);
        emit_load_u8(b, R_RAX, R_R11, OFF_OBJ_KIND);
        emit_cmp_r_imm(b, 0, R_RAX, OBJ_STRING);
        uint32_t j_arg_real = emit_jcc_placeholder(b, CC_NE);
        /* 参数：紧凑 ASCII（空串无论 ASCII 标志位如何都可快速判定） */
        emit_load32(b, R_RDX, R_R11, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        uint32_t j_arg_empty = emit_jcc_placeholder(b, CC_E);
        emit_load_u8(b, R_RAX, R_R11, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_E);
        emit_load64(b, R_R11, R_R11, OFF_OBJ_TEXT);
        emit_test_rr(b, 1, R_R11, R_R11);
        slow_jcc(b, fl, CC_E);
        emit_mov_ri32(b, R_RCX, 1);
        uint32_t j_arg_done1 = emit_jmp_placeholder(b);
        bind_here(b, j_arg_empty);
        emit_mov_ri32(b, R_RCX, 1);
        uint32_t j_arg_done_e = emit_jmp_placeholder(b);
        bind_here(b, j_arg_real);
        /* 参数：真实 String（仅 Latin1） */
        emit_load64(b, R_RAX, R_R11, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_E);
        emit_cmp_mem_u8(b, R_RAX, OFF_LC_IS_STRING, 1);
        slow_jcc(b, fl, CC_NE);
        emit_load64(b, R_RDX, R_R11, OFF_OBJ_SLOTS);
        emit_test_rr(b, 1, R_RDX, R_RDX);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RAX, R_R11, OFF_OBJ_SLOT_COUNT);
        emit_cmp_r_imm(b, 0, R_RAX, mx + 1);
        slow_jcc(b, fl, CC_L);
        emit_load32(b, R_RAX, R_RDX, csi * 8);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, fl, CC_NE);
        emit_load32(b, R_RDX, R_RDX, vsi * 8);
        emit_inline_heap_get_slow(b, fl);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_BYTE_ARRAY);
        slow_jcc(b, fl, CC_NE);
        emit_load64(b, R_R11, R_RAX, OFF_OBJ_INTS);
        emit_test_rr(b, 1, R_R11, R_R11);
        slow_jcc(b, fl, CC_E);
        emit_load32(b, R_RDX, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        slow_jcc(b, fl, CC_S);
        emit_mov_ri32(b, R_RCX, 4);
        uint32_t arg_done_off = b->len;
        patch_i32(b, j_arg_done1, (int32_t)((int64_t)arg_done_off - ((int64_t)j_arg_done1 + 4)));
        patch_i32(b, j_arg_done_e, (int32_t)((int64_t)arg_done_off - ((int64_t)j_arg_done_e + 4)));
        /* 公共比较：R8=接收者基址(int32 槽), R10=接收者长度, R11=参数基址,
           RDX=参数长度, RCX=参数步长(1/4)；R9 在取完 offset 后用作临时寄存器 */
        if (has_off) emit_load32(b, R_RAX, R_R9, 40);
        else emit_mov_ri32(b, R_RAX, 0);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        uint32_t j_off_neg = emit_jcc_placeholder(b, CC_S);
        emit_mov_rr32(b, R_R9, R_R10);
        emit_alu_rr(b, 0, 0x2Bu, R_R9, R_RDX); /* maxoff = rlen - alen */
        uint32_t j_too_long = emit_jcc_placeholder(b, CC_S);
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_R9); /* cmp offset, maxoff */
        uint32_t j_off_big = emit_jcc_placeholder(b, CC_G);
        /* R8 += offset*4（Latin1 字节槽每个 4 字节） */
        emit_mov_rr32(b, R_R9, R_RAX);
        emit_shl_imm(b, 1, R_R9, 2);
        emit_alu_rr(b, 1, 0x03u, R_R8, R_R9);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        uint32_t j_empty = emit_jcc_placeholder(b, CC_E);
        uint32_t sw_loop = b->len;
        emit_load32(b, R_RAX, R_R8, 0);
        emit_alu_ri32(b, R_RAX, 0xff, 4);
        emit_add_imm(b, 1, R_R8, 4);
        emit_cmp_r_imm(b, 0, R_RCX, 1);
        uint32_t j_arg_wide = emit_jcc_placeholder(b, CC_NE);
        emit_load_u8(b, R_R9, R_R11, 0);
        emit_add_imm(b, 1, R_R11, 1);
        uint32_t j_arg_cmp = emit_jmp_placeholder(b);
        bind_here(b, j_arg_wide);
        emit_load32(b, R_R9, R_R11, 0);
        emit_alu_ri32(b, R_R9, 0xff, 4);
        emit_add_imm(b, 1, R_R11, 4);
        uint32_t arg_cmp_off = b->len;
        patch_i32(b, j_arg_cmp, (int32_t)((int64_t)arg_cmp_off - ((int64_t)j_arg_cmp + 4)));
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_R9);
        uint32_t j_diff = emit_jcc_placeholder(b, CC_NE);
        emit_sub_imm(b, 0, R_RDX, 1);
        uint32_t j_back = emit_jcc_placeholder(b, CC_NE);
        patch_i32(b, j_back, (int32_t)((int64_t)sw_loop - ((int64_t)j_back + 4)));
        uint32_t sw_true = b->len;
        emit_mov_ri32(b, R_RCX, 1);
        uint32_t j_write = emit_jmp_placeholder(b);
        uint32_t sw_false = b->len;
        patch_i32(b, j_off_neg, (int32_t)((int64_t)sw_false - ((int64_t)j_off_neg + 4)));
        patch_i32(b, j_too_long, (int32_t)((int64_t)sw_false - ((int64_t)j_too_long + 4)));
        patch_i32(b, j_off_big, (int32_t)((int64_t)sw_false - ((int64_t)j_off_big + 4)));
        patch_i32(b, j_diff, (int32_t)((int64_t)sw_false - ((int64_t)j_diff + 4)));
        emit_mov_ri32(b, R_RCX, 0);
        uint32_t sw_write = b->len;
        patch_i32(b, j_empty, (int32_t)((int64_t)sw_true - ((int64_t)j_empty + 4)));
        patch_i32(b, j_write, (int32_t)((int64_t)sw_write - ((int64_t)j_write + 4)));
        emit_stack_slot_addr(b, R_R9, -need);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
        emit_sub_imm(b, 0, R_R15, need - 1);
        return emit_jmp_placeholder(b);
    }
    slow_jmp(b, fl);
    return emit_jmp_placeholder(b);
}

/* String.indexOf(String/String,int)/indexOf(int/int,int)/contains(CharSequence) 共用快路径。
   支持紧凑 ASCII 与真实 Latin1 String 的任意组合；其它编码/类型跳回存根。 */
static uint32_t emit_str_search_site(X64Buf *b, int sfk, int argc) {
    CsitSlowJmps fl;
    fl.n = 0;
    const int need = argc + 1;
    const int vsi = g_csit_str_vsi, csi = g_csit_str_csi;
    const int has_from = (sfk == SF_INDEXOF_STR_FROM || sfk == SF_INDEXOF_CHAR_FROM);
    const int is_contains = (sfk == SF_CONTAINS);
    const int is_char_arg = (sfk == SF_INDEXOF_CHAR || sfk == SF_INDEXOF_CHAR_FROM);
    emit_push(b, R_RDI);
    emit_push(b, R_RSI);
    emit_str_recv_guard(b, need, &fl);
    /* 接收者分类 → R8 数据基址、R10 字符长度、RDI 步长(1 紧凑 ASCII / 4 真实 Latin1 int32[]) */
    emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_KIND);
    emit_cmp_r_imm(b, 0, R_RAX, OBJ_STRING);
    uint32_t j_compact = emit_jcc_placeholder(b, CC_E);
    emit_cmp_r_imm(b, 0, R_RAX, OBJ_INSTANCE);
    slow_jcc(b, &fl, CC_NE);
    emit_load64(b, R_RAX, R_R10, OFF_OBJ_INST_CLASS);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &fl, CC_E);
    emit_cmp_mem_u8(b, R_RAX, OFF_LC_IS_STRING, 1);
    slow_jcc(b, &fl, CC_NE);
    uint32_t j_real_common = (uint32_t)-1;
    if (vsi >= 0 && csi >= 0) {
        const int mx = vsi > csi ? vsi : csi;
        emit_real_str_guard_slots(b, mx, &fl);
        emit_real_str_coder(b, csi, &fl);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_NE); /* 仅真实 Latin1(coder=0) */
        emit_real_str_value_arr(b, vsi, &fl);
        emit_load32(b, R_R10, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_R10, R_R10);
        slow_jcc(b, &fl, CC_S);
        emit_load64(b, R_R8, R_RAX, OFF_OBJ_INTS);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, &fl, CC_E);
        emit_mov_ri32(b, R_RDI, 4);
        j_real_common = emit_jmp_placeholder(b);
    } else {
        slow_jmp(b, &fl);
    }
    bind_here(b, j_compact);
    emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_TEXT_OWNED);
    emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
    emit_test_rr(b, 0, R_RAX, R_RAX);
    slow_jcc(b, &fl, CC_E);
    emit_load64(b, R_R8, R_R10, OFF_OBJ_TEXT);
    emit_test_rr(b, 1, R_R8, R_R8);
    slow_jcc(b, &fl, CC_E);
    emit_load32(b, R_R10, R_R10, OFF_OBJ_LENGTH);
    emit_test_rr(b, 0, R_R10, R_R10);
    slow_jcc(b, &fl, CC_S);
    emit_mov_ri32(b, R_RDI, 1);
    uint32_t common_off = b->len;
    if (j_real_common != (uint32_t)-1)
        patch_i32(b, j_real_common, (int32_t)((int64_t)common_off - ((int64_t)j_real_common + 4)));
    /* 公共入口：R8=接收者基址, R10=接收者字符数, RDI=接收者步长 */
    if (is_char_arg) {
        emit_cmp_mem_u8(b, R_R9, 16, VAL_INT);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RCX, R_R9, 24); /* 字符 */
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, &fl, CC_S); /* 负值交给存根 */
        emit_cmp_r_imm(b, 0, R_RCX, 0xFFFF);
        slow_jcc(b, &fl, CC_G); /* 补充字符交给存根 */
        /* 超出可匹配范围直接 -1：真实 Latin1 ≤255，紧凑 ASCII ≤127 */
        emit_cmp_r_imm(b, 0, R_RDI, 4);
        uint32_t j_ch_compact = emit_jcc_placeholder(b, CC_NE);
        emit_cmp_r_imm(b, 0, R_RCX, 255);
        uint32_t j_ch_big1 = emit_jcc_placeholder(b, CC_G);
        uint32_t j_ch_to_find = emit_jmp_placeholder(b);
        bind_here(b, j_ch_compact);
        emit_cmp_r_imm(b, 0, R_RCX, 127);
        uint32_t j_ch_big2 = emit_jcc_placeholder(b, CC_G);
        uint32_t ch_find_off = b->len;
        patch_i32(b, j_ch_to_find, (int32_t)((int64_t)ch_find_off - ((int64_t)j_ch_to_find + 4)));
        if (has_from) {
            emit_cmp_mem_u8(b, R_R9, 32, VAL_INT);
            slow_jcc(b, &fl, CC_NE);
            emit_load32(b, R_RDX, R_R9, 40);
        } else {
            emit_mov_ri32(b, R_RDX, 0);
        }
        emit_test_rr(b, 0, R_RDX, R_RDX);
        uint32_t j_from_nn = emit_jcc_placeholder(b, CC_NS);
        emit_mov_ri32(b, R_RDX, 0);
        bind_here(b, j_from_nn);
        emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_R10);
        uint32_t j_from_big = emit_jcc_placeholder(b, CC_GE);
        uint32_t ch_loop = b->len;
        emit_cmp_r_imm(b, 0, R_RDI, 4);
        uint32_t j_ch_compact_ld = emit_jcc_placeholder(b, CC_NE);
        emit_load32_sib(b, R_RAX, R_R8, R_RDX, 2);
        emit_alu_ri32(b, R_RAX, 0xff, 4);
        uint32_t j_ch_ld_done = emit_jmp_placeholder(b);
        bind_here(b, j_ch_compact_ld);
        emit_mov_rr32(b, R_RAX, R_RDX);
        emit_alu_rr(b, 1, 0x03u, R_RAX, R_R8);
        emit_load_u8(b, R_RAX, R_RAX, 0);
        bind_here(b, j_ch_ld_done);
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RCX);
        uint32_t j_ch_found = emit_jcc_placeholder(b, CC_E);
        emit_add_imm(b, 0, R_RDX, 1);
        emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_R10);
        uint32_t j_ch_back = emit_jcc_placeholder(b, CC_L);
        patch_i32(b, j_ch_back, (int32_t)((int64_t)ch_loop - ((int64_t)j_ch_back + 4)));
        uint32_t j_ch_notfound = emit_jmp_placeholder(b);
        uint32_t ch_notfound_off = b->len;
        patch_i32(b, j_ch_notfound, (int32_t)((int64_t)ch_notfound_off - ((int64_t)j_ch_notfound + 4)));
        emit_mov_ri32(b, R_RDX, -1);
        uint32_t j_ch_to_write1 = emit_jmp_placeholder(b);
        uint32_t ch_big_off = b->len;
        patch_i32(b, j_ch_big1, (int32_t)((int64_t)ch_big_off - ((int64_t)j_ch_big1 + 4)));
        patch_i32(b, j_ch_big2, (int32_t)((int64_t)ch_big_off - ((int64_t)j_ch_big2 + 4)));
        emit_mov_ri32(b, R_RDX, -1);
        uint32_t ch_write = b->len;
        patch_i32(b, j_ch_found, (int32_t)((int64_t)ch_write - ((int64_t)j_ch_found + 4)));
        patch_i32(b, j_ch_to_write1, (int32_t)((int64_t)ch_write - ((int64_t)j_ch_to_write1 + 4)));
        patch_i32(b, j_from_big, (int32_t)((int64_t)ch_notfound_off - ((int64_t)j_from_big + 4)));
        emit_stack_slot_addr(b, R_R9, -need);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RDX);
        emit_sub_imm(b, 0, R_R15, need - 1);
        emit_pop(b, R_RSI);
        emit_pop(b, R_RDI);
        uint32_t succ_ch = emit_jmp_placeholder(b);
        uint32_t slow_ch_off = b->len;
        for (int i = 0; i < fl.n; i++)
            patch_i32(b, fl.off[i], (int32_t)((int64_t)slow_ch_off - ((int64_t)fl.off[i] + 4)));
        emit_pop(b, R_RSI);
        emit_pop(b, R_RDI);
        return succ_ch;
    }
    /* ===== String / CharSequence 参数 ===== */
    emit_cmp_mem_u8(b, R_R9, 16, VAL_REF);
    slow_jcc(b, &fl, CC_NE);
    emit_load32(b, R_RDX, R_R9, 24);
    emit_inline_heap_get_slow(b, &fl);
    emit_mov_rr64(b, R_R11, R_RAX); /* 参数 Obj* */
    emit_load_u8(b, R_RAX, R_R11, OFF_OBJ_KIND);
    emit_cmp_r_imm(b, 0, R_RAX, OBJ_INSTANCE);
    uint32_t j_arg_real = emit_jcc_placeholder(b, CC_E);
    emit_cmp_r_imm(b, 0, R_RAX, OBJ_STRING);
    slow_jcc(b, &fl, CC_NE);
    emit_load_u8(b, R_RAX, R_R11, OFF_OBJ_TEXT_OWNED);
    emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
    emit_test_rr(b, 0, R_RAX, R_RAX);
    slow_jcc(b, &fl, CC_E);
    emit_load32(b, R_RDX, R_R11, OFF_OBJ_LENGTH);
    emit_test_rr(b, 0, R_RDX, R_RDX);
    slow_jcc(b, &fl, CC_S);
    emit_load64(b, R_R11, R_R11, OFF_OBJ_TEXT);
    emit_test_rr(b, 1, R_R11, R_R11);
    slow_jcc(b, &fl, CC_E);
    emit_mov_ri32(b, R_RSI, 1);
    uint32_t j_arg_compact_done = emit_jmp_placeholder(b);
    bind_here(b, j_arg_real);
    uint32_t j_arg_real_done = (uint32_t)-1;
    if (vsi >= 0 && csi >= 0) {
        const int mx = vsi > csi ? vsi : csi;
        emit_load64(b, R_RDX, R_R11, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_RDX, R_RDX);
        slow_jcc(b, &fl, CC_E);
        emit_cmp_mem_u8(b, R_RDX, OFF_LC_IS_STRING, 1);
        slow_jcc(b, &fl, CC_NE);
        emit_load64(b, R_RDX, R_R11, OFF_OBJ_SLOTS);
        emit_test_rr(b, 1, R_RDX, R_RDX);
        slow_jcc(b, &fl, CC_E);
        emit_load32(b, R_RAX, R_R11, OFF_OBJ_SLOT_COUNT);
        emit_cmp_r_imm(b, 0, R_RAX, mx + 1);
        slow_jcc(b, &fl, CC_L);
        emit_load32(b, R_RAX, R_RDX, csi * 8);
        emit_cmp_r_imm(b, 0, R_RAX, 1);
        slow_jcc(b, &fl, CC_A);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RDX, R_RDX, vsi * 8);
        emit_inline_heap_get_slow(b, &fl);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_BYTE_ARRAY);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RDX, R_RAX, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        slow_jcc(b, &fl, CC_S);
        emit_load64(b, R_R11, R_RAX, OFF_OBJ_INTS);
        emit_test_rr(b, 1, R_R11, R_R11);
        slow_jcc(b, &fl, CC_E);
        emit_mov_ri32(b, R_RSI, 4);
        j_arg_real_done = emit_jmp_placeholder(b);
    } else {
        slow_jmp(b, &fl);
    }
    uint32_t arg_done_off = b->len;
    patch_i32(b, j_arg_compact_done, (int32_t)((int64_t)arg_done_off - ((int64_t)j_arg_compact_done + 4)));
    if (j_arg_real_done != (uint32_t)-1)
        patch_i32(b, j_arg_real_done, (int32_t)((int64_t)arg_done_off - ((int64_t)j_arg_real_done + 4)));
    /* 公共搜索入口：R8 接收者基址, R10 接收者长度, RDI 接收者步长;
       R11 模式基址, RDX 模式长度, RSI 模式步长; R9 结果槽地址保持可用。 */
    if (has_from) {
        emit_cmp_mem_u8(b, R_R9, 32, VAL_INT);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RCX, R_R9, 40);
    } else {
        emit_mov_ri32(b, R_RCX, 0);
    }
    emit_test_rr(b, 0, R_RCX, R_RCX);
    uint32_t j_from_nonneg = emit_jcc_placeholder(b, CC_NS);
    emit_mov_ri32(b, R_RCX, 0);
    bind_here(b, j_from_nonneg);
    emit_test_rr(b, 0, R_RDX, R_RDX);
    uint32_t j_empty = emit_jcc_placeholder(b, CC_E);
    emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_R10); /* plen - rlen */
    uint32_t j_plen_big = emit_jcc_placeholder(b, CC_G);
    emit_alu_rr(b, 0, 0x2Bu, R_R10, R_RDX); /* R10 = rlen - plen = maxstart */
    emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_R10); /* from - maxstart */
    uint32_t j_from_over = emit_jcc_placeholder(b, CC_G);
    uint32_t outer_loop = b->len;
    emit_mov_ri32(b, R_R9, 0); /* j = 0 */
    uint32_t inner_loop = b->len;
    /* i = candidate(RCX) + j(R9) -> RAX */
    emit_mov_rr32(b, R_RAX, R_RCX);
    emit_alu_rr(b, 0, 0x03u, R_RAX, R_R9);
    /* 读取接收者第 i 个字符到 RAX */
    emit_cmp_r_imm(b, 0, R_RDI, 4);
    uint32_t j_r_compact = emit_jcc_placeholder(b, CC_NE);
    emit_load32_sib(b, R_RAX, R_R8, R_RAX, 2);
    emit_alu_ri32(b, R_RAX, 0xff, 4);
    uint32_t j_r_load_done = emit_jmp_placeholder(b);
    bind_here(b, j_r_compact);
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_R8);
    emit_load_u8(b, R_RAX, R_RAX, 0);
    bind_here(b, j_r_load_done);
    /* 比较模式第 j 个字符 */
    emit_cmp_r_imm(b, 0, R_RSI, 4);
    uint32_t j_p_compact = emit_jcc_placeholder(b, CC_NE);
    emit_cmp_mem8_sib_al(b, R_R11, R_R9, 2);
    uint32_t j_p_cmp_done = emit_jmp_placeholder(b);
    bind_here(b, j_p_compact);
    emit_cmp_mem8_sib_al(b, R_R11, R_R9, 0);
    bind_here(b, j_p_cmp_done);
    uint32_t j_diff = emit_jcc_placeholder(b, CC_NE);
    emit_add_imm(b, 0, R_R9, 1);
    emit_alu_rr(b, 0, 0x3Bu, R_R9, R_RDX); /* j - plen */
    uint32_t j_inner_back = emit_jcc_placeholder(b, CC_L);
    patch_i32(b, j_inner_back, (int32_t)((int64_t)inner_loop - ((int64_t)j_inner_back + 4)));
    uint32_t j_found = emit_jmp_placeholder(b);
    bind_here(b, j_diff);
    emit_add_imm(b, 0, R_RCX, 1);
    emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_R10);
    uint32_t j_outer_back = emit_jcc_placeholder(b, CC_LE);
    patch_i32(b, j_outer_back, (int32_t)((int64_t)outer_loop - ((int64_t)j_outer_back + 4)));
    /* 未找到 */
    uint32_t notfound_off = b->len;
    patch_i32(b, j_plen_big, (int32_t)((int64_t)notfound_off - ((int64_t)j_plen_big + 4)));
    patch_i32(b, j_from_over, (int32_t)((int64_t)notfound_off - ((int64_t)j_from_over + 4)));
    emit_mov_ri32(b, R_RCX, -1);
    uint32_t j_to_write1 = emit_jmp_placeholder(b);
    /* 空模式：返回 min(from, rlen) */
    uint32_t empty_off = b->len;
    patch_i32(b, j_empty, (int32_t)((int64_t)empty_off - ((int64_t)j_empty + 4)));
    emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_R10); /* from - rlen */
    uint32_t j_from_le = emit_jcc_placeholder(b, CC_LE);
    emit_mov_rr32(b, R_RCX, R_R10);
    bind_here(b, j_from_le);
    uint32_t write_off = b->len;
    patch_i32(b, j_found, (int32_t)((int64_t)write_off - ((int64_t)j_found + 4)));
    patch_i32(b, j_to_write1, (int32_t)((int64_t)write_off - ((int64_t)j_to_write1 + 4)));
    if (is_contains) {
        emit_test_rr(b, 0, R_RCX, R_RCX);
        emit_setcc(b, CC_GE, R_RCX);
        emit_alu_ri32(b, R_RCX, 0xff, 4);
    }
    emit_stack_slot_addr(b, R_R9, -need);
    emit_store_u8_imm(b, R_R9, 0, VAL_INT);
    emit_store32(b, R_R9, 8, R_RCX);
    emit_sub_imm(b, 0, R_R15, need - 1);
    emit_pop(b, R_RSI);
    emit_pop(b, R_RDI);
    uint32_t succ = emit_jmp_placeholder(b);
    uint32_t slow_off = b->len;
    for (int i = 0; i < fl.n; i++)
        patch_i32(b, fl.off[i], (int32_t)((int64_t)slow_off - ((int64_t)fl.off[i] + 4)));
    emit_pop(b, R_RSI);
    emit_pop(b, R_RDI);
    return succ;
}

static uint32_t emit_string_fast_site(X64Buf *b, int sfk, int argc) {
    if (sfk >= SF_INDEXOF_STR && sfk <= SF_CONTAINS)
        return emit_str_search_site(b, sfk, argc);
    CsitSlowJmps fl;
    fl.n = 0;
    const int need = argc + 1;
    uint32_t succ = 0;
    if (sfk == SF_TOSTRING) {
        emit_str_recv_guard(b, 1, &fl);
        emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_KIND);
        emit_cmp_r_imm(b, 0, R_RAX, OBJ_STRING);
        uint32_t j_str_ok = emit_jcc_placeholder(b, CC_E);
        emit_cmp_r_imm(b, 0, R_RAX, OBJ_INSTANCE);
        slow_jcc(b, &fl, CC_NE);
        emit_load64(b, R_RAX, R_R10, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_E);
        emit_cmp_mem_u8(b, R_RAX, OFF_LC_IS_STRING, 1);
        slow_jcc(b, &fl, CC_NE);
        bind_here(b, j_str_ok);
        succ = emit_jmp_placeholder(b);
        uint32_t fl_off = b->len;
        for (int i = 0; i < fl.n; i++)
            patch_i32(b, fl.off[i], (int32_t)((int64_t)fl_off - ((int64_t)fl.off[i] + 4)));
        return succ;
    }
    emit_str_recv_guard(b, need, &fl);
    /* 紧凑 OBJ_STRING 或已物化真实 String 实例（OBJ_INSTANCE + is_string_class） */
    emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_KIND);
    emit_cmp_r_imm(b, 0, R_RAX, OBJ_STRING);
    uint32_t j_compact = emit_jcc_placeholder(b, CC_E);
    emit_cmp_r_imm(b, 0, R_RAX, OBJ_INSTANCE);
    slow_jcc(b, &fl, CC_NE);
    emit_load64(b, R_RAX, R_R10, OFF_OBJ_INST_CLASS);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &fl, CC_E);
    emit_cmp_mem_u8(b, R_RAX, OFF_LC_IS_STRING, 1);
    slow_jcc(b, &fl, CC_NE);
    uint32_t real_succ = emit_real_string_fast(b, sfk, argc, &fl);
    bind_here(b, j_compact);
    /* 紧凑字符串路径（R10=Obj*，R9=&stack[sp-need]） */
    if (sfk == SF_LENGTH) {
        emit_load32(b, R_RAX, R_R10, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_S);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RAX);
    } else if (sfk == SF_ISEMPTY) {
        emit_load32(b, R_RAX, R_R10, OFF_OBJ_LENGTH);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_S);
        emit_setcc(b, CC_E, R_RCX);
        emit_alu_ri32(b, R_RCX, 0xff, 4);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
    } else if (sfk == SF_CODER) {
        emit_load32(b, R_RAX, R_R10, OFF_OBJ_NATIVE_AUX);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RAX);
    } else if (sfk == SF_ISLATIN1) {
        emit_load32(b, R_RAX, R_R10, OFF_OBJ_NATIVE_AUX);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        emit_setcc(b, CC_E, R_RCX);
        emit_alu_ri32(b, R_RCX, 0xff, 4);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
    } else if (sfk == SF_HASHCODE) {
        emit_load32(b, R_RAX, R_R10, OFF_OBJ_NATIVE_FD);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_E);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RAX);
    } else if (sfk == SF_CHARAT) {
        /* receiver 必须是纯 ASCII 紧凑串，参数 idx 是 [0,length) 的 int */
        emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_E);
        emit_cmp_mem_u8(b, R_R9, 16, VAL_INT);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RDX, R_R9, 24);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        slow_jcc(b, &fl, CC_S);
        emit_load32(b, R_RCX, R_R10, OFF_OBJ_LENGTH);
        emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_RCX); /* cmp idx, length */
        slow_jcc(b, &fl, CC_GE);
        emit_load64(b, R_RAX, R_R10, OFF_OBJ_TEXT);
        emit_alu_rr(b, 1, 0x03u, R_RAX, R_RDX); /* text + idx */
        emit_load_u8(b, R_RCX, R_RAX, 0);
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
        emit_sub_imm(b, 0, R_R15, 1);
    } else if (sfk == SF_EQUALS) {
        emit_cmp_mem_u8(b, R_R9, 16, VAL_REF);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RCX, R_R9, 8);
        emit_load32(b, R_RDX, R_R9, 24);
        emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_RDX);
        uint32_t j_same = emit_jcc_placeholder(b, CC_E);
        emit_inline_heap_get_slow(b, &fl);
        emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_STRING);
        slow_jcc(b, &fl, CC_NE);
        emit_load_u8(b, R_RCX, R_R10, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RCX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, &fl, CC_E);
        emit_load_u8(b, R_RCX, R_RAX, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RCX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        slow_jcc(b, &fl, CC_E);
        emit_load32(b, R_RCX, R_R10, OFF_OBJ_LENGTH);
        emit_load32(b, R_RDX, R_RAX, OFF_OBJ_LENGTH);
        emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_RDX);
        uint32_t j_neq = emit_jcc_placeholder(b, CC_NE);
        emit_load64(b, R_R8, R_R10, OFF_OBJ_TEXT);
        emit_load64(b, R_R11, R_RAX, OFF_OBJ_TEXT);
        emit_test_rr(b, 0, R_RCX, R_RCX);
        uint32_t j_empty = emit_jcc_placeholder(b, CC_E);
        uint32_t loop_off = b->len;
        emit_load_u8(b, R_RAX, R_R8, 0);
        emit_load_u8(b, R_RDX, R_R11, 0);
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDX);
        uint32_t j_diff = emit_jcc_placeholder(b, CC_NE);
        emit_add_imm(b, 1, R_R8, 1);
        emit_add_imm(b, 1, R_R11, 1);
        emit_sub_imm(b, 0, R_RCX, 1);
        uint32_t back = emit_jcc_placeholder(b, CC_NE);
        patch_i32(b, back, (int32_t)((int64_t)loop_off - ((int64_t)back + 4)));
        uint32_t true_off = b->len;
        patch_i32(b, j_same, (int32_t)((int64_t)true_off - ((int64_t)j_same + 4)));
        patch_i32(b, j_empty, (int32_t)((int64_t)true_off - ((int64_t)j_empty + 4)));
        emit_mov_ri32(b, R_RCX, 1);
        uint32_t j_wfalse = emit_jmp_placeholder(b);
        uint32_t false_off = b->len;
        patch_i32(b, j_neq, (int32_t)((int64_t)false_off - ((int64_t)j_neq + 4)));
        patch_i32(b, j_diff, (int32_t)((int64_t)false_off - ((int64_t)j_diff + 4)));
        emit_mov_ri32(b, R_RCX, 0);
        uint32_t write_off = b->len;
        patch_i32(b, j_wfalse, (int32_t)((int64_t)write_off - ((int64_t)j_wfalse + 4)));
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
        emit_sub_imm(b, 0, R_R15, 1);
    } else if (sfk == SF_STARTSWITH1 || sfk == SF_STARTSWITH2) {
        const int has_off = (sfk == SF_STARTSWITH2);
        const int vsi = g_csit_str_vsi, csi = g_csit_str_csi;
        /* 接收者：紧凑 ASCII 串 */
        emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        slow_jcc(b, &fl, CC_E);
        emit_cmp_mem_u8(b, R_R9, 16, VAL_REF);
        slow_jcc(b, &fl, CC_NE);
        if (has_off) {
            emit_cmp_mem_u8(b, R_R9, 32, VAL_INT);
            slow_jcc(b, &fl, CC_NE);
        }
        emit_load32(b, R_RDX, R_R9, 24);
        emit_inline_heap_get_slow(b, &fl); /* RAX = arg obj */
        emit_load_u8(b, R_RDX, R_RAX, OFF_OBJ_KIND);
        emit_cmp_r_imm(b, 0, R_RDX, OBJ_STRING);
        uint32_t j_arg_real = emit_jcc_placeholder(b, CC_NE);

        /* --- 参数：紧凑字符串 --- */
        emit_load32(b, R_RCX, R_RAX, OFF_OBJ_LENGTH); /* arg len */
        emit_test_rr(b, 0, R_RCX, R_RCX);
        uint32_t j_c_empty = emit_jcc_placeholder(b, CC_E);
        emit_load_u8(b, R_RDX, R_RAX, OFF_OBJ_TEXT_OWNED);
        emit_alu_ri32(b, R_RDX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
        emit_test_rr(b, 0, R_RDX, R_RDX);
        slow_jcc(b, &fl, CC_E);
        emit_load64(b, R_R8, R_RAX, OFF_OBJ_TEXT); /* R8 = arg text */
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, &fl, CC_E);
        uint32_t j_c_loaded = emit_jmp_placeholder(b);
        bind_here(b, j_c_empty);
        emit_mov_ri32(b, R_R8, 0);
        bind_here(b, j_c_loaded);
        emit_load32(b, R_RDX, R_R10, OFF_OBJ_LENGTH); /* recv len */
        if (has_off) emit_load32(b, R_RAX, R_R9, 40);
        else emit_mov_ri32(b, R_RAX, 0);
        emit_test_rr(b, 0, R_RAX, R_RAX);
        uint32_t j_c_neg = emit_jcc_placeholder(b, CC_S);
        emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_RCX); /* cmp recvlen, arglen */
        uint32_t j_c_long = emit_jcc_placeholder(b, CC_L);
        emit_alu_rr(b, 0, 0x2Bu, R_RDX, R_RCX); /* maxoff = recvlen - arglen */
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDX); /* cmp offset, maxoff */
        uint32_t j_c_big = emit_jcc_placeholder(b, CC_G);
        emit_load64(b, R_R11, R_R10, OFF_OBJ_TEXT);
        emit_alu_rr(b, 1, 0x03u, R_R11, R_RAX); /* recv text + offset */
        emit_test_rr(b, 0, R_RCX, R_RCX);
        uint32_t j_c_true = emit_jcc_placeholder(b, CC_E);
        uint32_t c_loop = b->len;
        emit_load_u8(b, R_RAX, R_R11, 0);
        emit_load_u8(b, R_RDX, R_R8, 0);
        emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDX);
        uint32_t j_c_diff = emit_jcc_placeholder(b, CC_NE);
        emit_add_imm(b, 1, R_R11, 1);
        emit_add_imm(b, 1, R_R8, 1);
        emit_sub_imm(b, 1, R_RCX, 1);
        uint32_t c_back = emit_jcc_placeholder(b, CC_NE);
        patch_i32(b, c_back, (int32_t)((int64_t)c_loop - ((int64_t)c_back + 4)));
        bind_here(b, j_c_true);
        emit_mov_ri32(b, R_RCX, 1);
        uint32_t j_c_wfalse = emit_jmp_placeholder(b);
        uint32_t c_false = b->len;
        patch_i32(b, j_c_neg, (int32_t)((int64_t)c_false - ((int64_t)j_c_neg + 4)));
        patch_i32(b, j_c_long, (int32_t)((int64_t)c_false - ((int64_t)j_c_long + 4)));
        patch_i32(b, j_c_big, (int32_t)((int64_t)c_false - ((int64_t)j_c_big + 4)));
        patch_i32(b, j_c_diff, (int32_t)((int64_t)c_false - ((int64_t)j_c_diff + 4)));
        emit_mov_ri32(b, R_RCX, 0);
        uint32_t c_write = b->len;
        patch_i32(b, j_c_wfalse, (int32_t)((int64_t)c_write - ((int64_t)j_c_wfalse + 4)));
        emit_store_u8_imm(b, R_R9, 0, VAL_INT);
        emit_store32(b, R_R9, 8, R_RCX);
        uint32_t j_c_done = emit_jmp_placeholder(b);

        /* --- 参数：真实 String 实例（仅 Latin1） --- */
        bind_here(b, j_arg_real);
        emit_cmp_r_imm(b, 0, R_RDX, OBJ_INSTANCE);
        slow_jcc(b, &fl, CC_NE);
        emit_load64(b, R_R8, R_RAX, OFF_OBJ_INST_CLASS);
        emit_test_rr(b, 1, R_R8, R_R8);
        slow_jcc(b, &fl, CC_E);
        emit_cmp_mem_u8(b, R_R8, OFF_LC_IS_STRING, 1);
        slow_jcc(b, &fl, CC_NE);
        if (vsi < 0 || csi < 0) {
            slow_jmp(b, &fl);
        } else {
            const int mx = vsi > csi ? vsi : csi;
            emit_load64(b, R_R8, R_RAX, OFF_OBJ_SLOTS);
            emit_test_rr(b, 1, R_R8, R_R8);
            slow_jcc(b, &fl, CC_E);
            emit_load32(b, R_RDX, R_RAX, OFF_OBJ_SLOT_COUNT);
            emit_cmp_r_imm(b, 0, R_RDX, mx + 1);
            slow_jcc(b, &fl, CC_L);
            emit_load32(b, R_RDX, R_R8, csi * 8);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_NE); /* coder 必须为 Latin1(0) */
            emit_load32(b, R_RDX, R_R8, vsi * 8);
            emit_inline_heap_get_slow(b, &fl); /* RAX = byte[] */
            emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_BYTE_ARRAY);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_R11, R_RAX, OFF_OBJ_INTS);
            emit_test_rr(b, 1, R_R11, R_R11);
            slow_jcc(b, &fl, CC_E);
            emit_load32(b, R_RCX, R_RAX, OFF_OBJ_LENGTH);
            emit_test_rr(b, 0, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_S);
            emit_load32(b, R_RDX, R_R10, OFF_OBJ_LENGTH);
            emit_load64(b, R_R8, R_R10, OFF_OBJ_TEXT);
            if (has_off) emit_load32(b, R_RAX, R_R9, 40);
            else emit_mov_ri32(b, R_RAX, 0);
            emit_test_rr(b, 0, R_RAX, R_RAX);
            uint32_t j_r_neg = emit_jcc_placeholder(b, CC_S);
            emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_RCX);
            uint32_t j_r_long = emit_jcc_placeholder(b, CC_L);
            emit_alu_rr(b, 0, 0x2Bu, R_RDX, R_RCX);
            emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDX);
            uint32_t j_r_big = emit_jcc_placeholder(b, CC_G);
            emit_alu_rr(b, 1, 0x03u, R_R8, R_RAX); /* recv text + offset */
            emit_test_rr(b, 0, R_RCX, R_RCX);
            uint32_t j_r_true = emit_jcc_placeholder(b, CC_E);
            uint32_t r_loop = b->len;
            emit_load_u8(b, R_RDX, R_R8, 0);
            emit_load32(b, R_RAX, R_R11, 0);
            emit_alu_ri32(b, R_RAX, 0xff, 4);
            emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_RAX);
            uint32_t j_r_diff = emit_jcc_placeholder(b, CC_NE);
            emit_add_imm(b, 1, R_R8, 1);
            emit_add_imm(b, 1, R_R11, 4);
            emit_sub_imm(b, 1, R_RCX, 1);
            uint32_t r_back = emit_jcc_placeholder(b, CC_NE);
            patch_i32(b, r_back, (int32_t)((int64_t)r_loop - ((int64_t)r_back + 4)));
            bind_here(b, j_r_true);
            emit_mov_ri32(b, R_RCX, 1);
            uint32_t j_r_wfalse = emit_jmp_placeholder(b);
            uint32_t r_false = b->len;
            patch_i32(b, j_r_neg, (int32_t)((int64_t)r_false - ((int64_t)j_r_neg + 4)));
            patch_i32(b, j_r_long, (int32_t)((int64_t)r_false - ((int64_t)j_r_long + 4)));
            patch_i32(b, j_r_big, (int32_t)((int64_t)r_false - ((int64_t)j_r_big + 4)));
            patch_i32(b, j_r_diff, (int32_t)((int64_t)r_false - ((int64_t)j_r_diff + 4)));
            emit_mov_ri32(b, R_RCX, 0);
            uint32_t r_write = b->len;
            patch_i32(b, j_r_wfalse, (int32_t)((int64_t)r_write - ((int64_t)j_r_wfalse + 4)));
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RCX);
            uint32_t r_done = b->len;
            patch_i32(b, j_c_done, (int32_t)((int64_t)r_done - ((int64_t)j_c_done + 4)));
        }
        emit_sub_imm(b, 0, R_R15, need - 1);
    } else {
        uint32_t fl_off = b->len;
        for (int i = 0; i < fl.n; i++)
            patch_i32(b, fl.off[i], (int32_t)((int64_t)fl_off - ((int64_t)fl.off[i] + 4)));
        return (uint32_t)-1;
    }
    uint32_t join_off = b->len;
    patch_i32(b, real_succ, (int32_t)((int64_t)join_off - ((int64_t)real_succ + 4)));
    succ = emit_jmp_placeholder(b);
    uint32_t fl_off = b->len;
    for (int i = 0; i < fl.n; i++)
        patch_i32(b, fl.off[i], (int32_t)((int64_t)fl_off - ((int64_t)fl.off[i] + 4)));
    return succ;
}

/* ===== 高频 VM 内建虚方法（fast_tag=7）在 CSIT 机器码里的快路径 ===== */
enum {
    VFF_NONE = 0, VFF_CLS_GETNAME, VFF_CLS_ISARRAY, VFF_CLS_ISPRIMITIVE,
    VFF_MTH_GETNAME, VFF_MTH_GETMODIFIERS, VFF_MTH_GETDECLCLASS,
    VFF_MTH_ISBRIDGE, VFF_OBJ_GETCLASS, VFF_REFQ_POLL, VFF_BOOL_VALUE,
    VFF_OBJ_HASHCODE, VFF_CLS_GETSUPERCLASS, VFF_CLS_ASSIGNABLE,
    VFF_MTH_PARAMCOUNT
};

static int csit_vfb_fast_kind_cp(const char *own, const char *name,
                                 const char *desc, int argc, uint8_t op) {
    if (!own || !name || !desc) return VFF_NONE;
    if (op != 0xb6u && op != 0xb9u) return VFF_NONE;
    if (strcmp(own, "java/lang/Class") == 0) {
        if (strcmp(name, "isAssignableFrom") == 0 && argc == 1 &&
            strcmp(desc, "(Ljava/lang/Class;)Z") == 0)
            return VFF_CLS_ASSIGNABLE;
        if (argc != 0) return VFF_NONE;
        if (strcmp(name, "getName") == 0 && strcmp(desc, "()Ljava/lang/String;") == 0)
            return VFF_CLS_GETNAME;
        if (strcmp(name, "isArray") == 0 && strcmp(desc, "()Z") == 0)
            return VFF_CLS_ISARRAY;
        if (strcmp(name, "isPrimitive") == 0 && strcmp(desc, "()Z") == 0)
            return VFF_CLS_ISPRIMITIVE;
        if (strcmp(name, "getSuperclass") == 0 &&
            strcmp(desc, "()Ljava/lang/Class;") == 0)
            return VFF_CLS_GETSUPERCLASS;
        return VFF_NONE;
    }
    if (strcmp(own, "java/lang/reflect/Method") == 0 ||
        strcmp(own, "java/lang/reflect/Executable") == 0) {
        if (argc != 0) return VFF_NONE;
        if (strcmp(name, "getName") == 0 && strcmp(desc, "()Ljava/lang/String;") == 0)
            return VFF_MTH_GETNAME;
        if (strcmp(name, "getModifiers") == 0 && strcmp(desc, "()I") == 0)
            return VFF_MTH_GETMODIFIERS;
        if (strcmp(name, "getDeclaringClass") == 0 &&
            strcmp(desc, "()Ljava/lang/Class;") == 0)
            return VFF_MTH_GETDECLCLASS;
        if (strcmp(name, "isBridge") == 0 && strcmp(desc, "()Z") == 0)
            return VFF_MTH_ISBRIDGE;
        if (strcmp(name, "getParameterCount") == 0 && strcmp(desc, "()I") == 0)
            return VFF_MTH_PARAMCOUNT;
        return VFF_NONE;
    }
    if (argc != 0) return VFF_NONE;
    if (strcmp(own, "java/lang/Object") == 0) {
        if (strcmp(name, "getClass") == 0 && strcmp(desc, "()Ljava/lang/Class;") == 0)
            return VFF_OBJ_GETCLASS;
        if (strcmp(name, "hashCode") == 0 && strcmp(desc, "()I") == 0)
            return VFF_OBJ_HASHCODE;
    }
    if (strcmp(own, "java/lang/ref/ReferenceQueue") == 0 &&
        (strcmp(name, "poll") == 0 || strcmp(name, "reallyPoll") == 0) &&
        strcmp(desc, "()Ljava/lang/ref/Reference;") == 0)
        return VFF_REFQ_POLL;
    if (strcmp(own, "java/lang/Boolean") == 0 && strcmp(name, "booleanValue") == 0 &&
        strcmp(desc, "()Z") == 0)
        return VFF_BOOL_VALUE;
    return VFF_NONE;
}

static uint32_t emit_vfb_fast_site(X64Buf *b, int vff, int argc) {
    CsitSlowJmps fl;
    fl.n = 0;
    const int need = argc + 1;
    emit_cmp_r_imm(b, 0, R_R15, need);
    slow_jcc(b, &fl, CC_L);
    emit_stack_slot_addr(b, R_R9, -need);
    if (vff == VFF_REFQ_POLL) {
        emit_store_u8_imm(b, R_R9, 0, VAL_NULL);
        emit_store32_imm(b, R_R9, 8, 0);
    } else {
        emit_cmp_mem_u8(b, R_R9, 0, VAL_REF);
        slow_jcc(b, &fl, CC_NE);
        emit_load32(b, R_RDX, R_R9, 8);
        emit_mov_rr32(b, R_R8, R_RDX); /* 接收者句柄：身份哈希/相等判定用 */
        emit_inline_heap_get_slow(b, &fl);
        emit_mov_rr64(b, R_R10, R_RAX);
        if (vff == VFF_CLS_GETNAME) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_CLASS);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_RDX, R_R10, OFF_OBJ_NATIVE_HANDLE);
            emit_test_rr(b, 1, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_LE);
            emit_sub_imm(b, 1, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_REF);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_CLS_ISARRAY) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_CLASS);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_RDX, R_R10, OFF_OBJ_TEXT);
            emit_test_rr(b, 1, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_E);
            emit_load_u8(b, R_RCX, R_RDX, 0);
            emit_cmp_r_imm(b, 0, R_RCX, '[');
            emit_setcc(b, CC_E, R_RCX);
            emit_alu_ri32(b, R_RCX, 0xff, 4);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RCX);
        } else if (vff == VFF_CLS_ISPRIMITIVE) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_CLASS);
            slow_jcc(b, &fl, CC_NE);
            emit_load_u8(b, R_RCX, R_R10, OFF_OBJ_ELEM_KIND);
            emit_test_rr(b, 0, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_E);
            emit_cmp_r_imm(b, 0, R_RCX, 2);
            emit_setcc(b, CC_E, R_RDX);
            emit_alu_ri32(b, R_RDX, 0xff, 4);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_CLS_GETSUPERCLASS) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_CLASS);
            slow_jcc(b, &fl, CC_NE);
            emit_load32(b, R_RAX, R_R10, OFF_OBJ_NATIVE_AUX);
            emit_cmp_r_imm(b, 0, R_RAX, 1);
            slow_jcc(b, &fl, CC_E); /* 合成类：交给存根 */
            emit_load64(b, R_R8, R_R10, OFF_OBJ_OWNER_LC);
            emit_test_rr(b, 1, R_R8, R_R8);
            slow_jcc(b, &fl, CC_E);
            emit_cmp_mem_i32(b, R_R8, OFF_LC_SUPER_LINKED, 0);
            slow_jcc(b, &fl, CC_E); /* 父类尚未链接：首次交存根 */
            emit_load64(b, R_R11, R_R8, OFF_LC_SUPER);
            emit_test_rr(b, 1, R_R11, R_R11);
            uint32_t j_sup_null = emit_jcc_placeholder(b, CC_E);
            emit_load32(b, R_RDX, R_R11, OFF_LC_CLASS_OBJ_H1);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_E); /* Class 对象未缓存：首次交存根 */
            emit_sub_imm(b, 0, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_REF);
            emit_store32(b, R_R9, 8, R_RDX);
            uint32_t j_sup_done = emit_jmp_placeholder(b);
            bind_here(b, j_sup_null);
            emit_store_u8_imm(b, R_R9, 0, VAL_NULL);
            emit_store32_imm(b, R_R9, 8, 0);
            uint32_t sup_done_off = b->len;
            patch_i32(b, j_sup_done, (int32_t)((int64_t)sup_done_off - ((int64_t)j_sup_done + 4)));
        } else if (vff == VFF_MTH_PARAMCOUNT) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_METHOD);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_R11, R_R10, OFF_OBJ_FIELD_DESC);
            emit_test_rr(b, 1, R_R11, R_R11);
            slow_jcc(b, &fl, CC_E);
            emit_load_u8(b, R_RAX, R_R11, 0);
            emit_cmp_r_imm(b, 0, R_RAX, '(');
            slow_jcc(b, &fl, CC_NE);
            emit_add_imm(b, 1, R_R11, 1);
            emit_mov_ri32(b, R_RDX, 0);
            uint32_t p_loop = b->len;
            emit_load_u8(b, R_RAX, R_R11, 0);
            emit_cmp_r_imm(b, 0, R_RAX, ')');
            uint32_t j_p_done = emit_jcc_placeholder(b, CC_E);
            emit_cmp_r_imm(b, 0, R_RAX, '[');
            uint32_t j_p_arr = emit_jcc_placeholder(b, CC_E);
            emit_cmp_r_imm(b, 0, R_RAX, 'L');
            uint32_t j_p_obj = emit_jcc_placeholder(b, CC_E);
            /* 基本类型参数：计数 +1，前进 1 字节 */
            emit_add_imm(b, 0, R_RDX, 1);
            emit_add_imm(b, 1, R_R11, 1);
            uint32_t j_p_back1 = emit_jmp_placeholder(b);
            /* 引用类型参数：计数 +1，扫描到 ';' 后前进 */
            bind_here(b, j_p_obj);
            emit_add_imm(b, 0, R_RDX, 1);
            uint32_t p_obj_loop = b->len;
            emit_add_imm(b, 1, R_R11, 1);
            emit_load_u8(b, R_RAX, R_R11, 0);
            emit_cmp_r_imm(b, 0, R_RAX, ';');
            uint32_t j_p_obj_back = emit_jcc_placeholder(b, CC_NE);
            patch_i32(b, j_p_obj_back, (int32_t)((int64_t)p_obj_loop - ((int64_t)j_p_obj_back + 4)));
            emit_add_imm(b, 1, R_R11, 1);
            uint32_t j_p_back2 = emit_jmp_placeholder(b);
            /* 数组维度：只前进，不单独计数 */
            bind_here(b, j_p_arr);
            emit_add_imm(b, 1, R_R11, 1);
            uint32_t j_p_back3 = emit_jmp_placeholder(b);
            uint32_t p_back_off = b->len;
            patch_i32(b, j_p_back1, (int32_t)((int64_t)p_back_off - ((int64_t)j_p_back1 + 4)));
            patch_i32(b, j_p_back2, (int32_t)((int64_t)p_back_off - ((int64_t)j_p_back2 + 4)));
            patch_i32(b, j_p_back3, (int32_t)((int64_t)p_back_off - ((int64_t)j_p_back3 + 4)));
            emit_alu_rr(b, 0, 0x3Bu, R_R11, R_R11); /* 清标志 */
            uint32_t j_p_back4 = emit_jmp_placeholder(b);
            (void)j_p_back4;
            patch_i32(b, j_p_back4, (int32_t)((int64_t)p_loop - ((int64_t)j_p_back4 + 4)));
            uint32_t p_done_off = b->len;
            patch_i32(b, j_p_done, (int32_t)((int64_t)p_done_off - ((int64_t)j_p_done + 4)));
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_CLS_ASSIGNABLE) {
            uint32_t aj[4]; int aj_n = 0;
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_CLASS);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_R11, R_R10, OFF_OBJ_TEXT);
            emit_test_rr(b, 1, R_R11, R_R11);
            slow_jcc(b, &fl, CC_E);
            emit_cmp_mem_u8(b, R_R9, 16, VAL_REF);
            slow_jcc(b, &fl, CC_NE);
            emit_load32(b, R_RDX, R_R9, 24); /* 参数 Class 句柄 */
            emit_alu_rr(b, 0, 0x3Bu, R_RDX, R_R8);
            uint32_t j_a_same = emit_jcc_placeholder(b, CC_E);
            emit_inline_heap_get_slow(b, &fl); /* RAX = 参数 Class Obj* */
            emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_CLASS);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_RCX, R_RAX, OFF_OBJ_TEXT);
            emit_test_rr(b, 1, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_E);
            emit_alu_rr(b, 0, 0x3Bu, R_RCX, R_R11);
            uint32_t j_a_same2 = emit_jcc_placeholder(b, CC_E);
            /* 接收者类元数据（可能尚未缓存，首次交存根） */
            emit_load64(b, R_RDX, R_R10, OFF_OBJ_OWNER_LC);
            emit_test_rr(b, 1, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_E);
            emit_cmp_mem_u8(b, R_RDX, OFF_LC_IS_OBJECT_CLASS, 0);
            uint32_t j_a_true0 = emit_jcc_placeholder(b, CC_NE);
            /* 目标是接口：涉及接口实现遍历，交存根 */
            emit_loadzx16(b, R_RCX, R_RDX, OFF_LC_CF_ACCESS);
            emit_alu_ri32(b, R_RCX, 0x0200, 4);
            emit_test_rr(b, 0, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_NE);
            /* sub 类元数据 */
            emit_load64(b, R_RCX, R_RAX, OFF_OBJ_OWNER_LC);
            emit_test_rr(b, 1, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_E);
            emit_mov_rr64(b, R_R11, R_RCX); /* c = sub */
            emit_mov_ri32(b, R_RCX, 64);    /* 深度上限 */
            uint32_t a_loop = b->len;
            emit_alu_rr(b, 0, 0x3Bu, R_R11, R_RDX); /* cmp c, sup */
            uint32_t j_a_found = emit_jcc_placeholder(b, CC_E);
            emit_test_rr(b, 1, R_R11, R_R11);
            uint32_t j_a_false0 = emit_jcc_placeholder(b, CC_E);
            emit_cmp_mem_i32(b, R_R11, OFF_LC_SUPER_LINKED, 0);
            slow_jcc(b, &fl, CC_E); /* 未链接父类：交存根 ensure_super */
            emit_load64(b, R_R11, R_R11, OFF_LC_SUPER);
            emit_sub_imm(b, 0, R_RCX, 1);
            uint32_t j_a_back = emit_jcc_placeholder(b, CC_NE);
            patch_i32(b, j_a_back, (int32_t)((int64_t)a_loop - ((int64_t)j_a_back + 4)));
            slow_jmp(b, &fl);
            /* true */
            uint32_t a_true_off = b->len;
            patch_i32(b, j_a_true0, (int32_t)((int64_t)a_true_off - ((int64_t)j_a_true0 + 4)));
            bind_here(b, j_a_true0);
            patch_i32(b, j_a_same, (int32_t)((int64_t)a_true_off - ((int64_t)j_a_same + 4)));
            patch_i32(b, j_a_same2, (int32_t)((int64_t)a_true_off - ((int64_t)j_a_same2 + 4)));
            patch_i32(b, j_a_found, (int32_t)((int64_t)a_true_off - ((int64_t)j_a_found + 4)));
            emit_mov_ri32(b, R_RCX, 1);
            aj[aj_n++] = emit_jmp_placeholder(b);
            /* false */
            uint32_t a_false_off = b->len;
            bind_here(b, j_a_false0);
            emit_mov_ri32(b, R_RCX, 0);
            uint32_t a_write = b->len;
            patch_i32(b, aj[0], (int32_t)((int64_t)a_write - ((int64_t)aj[0] + 4)));
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RCX);
        } else if (vff == VFF_MTH_GETNAME) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_METHOD);
            slow_jcc(b, &fl, CC_NE);
            emit_load32(b, R_RDX, R_R10, OFF_OBJ_SLOT_COUNT);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_E);
            emit_sub_imm(b, 0, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_REF);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_MTH_GETMODIFIERS) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_METHOD);
            slow_jcc(b, &fl, CC_NE);
            emit_loadzx16(b, R_RDX, R_R10, OFF_OBJ_CP_INDEX);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_MTH_GETDECLCLASS) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_METHOD);
            slow_jcc(b, &fl, CC_NE);
            emit_load32(b, R_RDX, R_R10, OFF_OBJ_SLOTS);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_E);
            emit_sub_imm(b, 0, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_REF);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_MTH_ISBRIDGE) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_METHOD);
            slow_jcc(b, &fl, CC_NE);
            emit_loadzx16(b, R_RDX, R_R10, OFF_OBJ_CP_INDEX);
            emit_alu_ri32(b, R_RDX, 0x40, 4);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            emit_setcc(b, CC_NE, R_RDX);
            emit_alu_ri32(b, R_RDX, 0xff, 4);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_BOOL_VALUE) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_INSTANCE);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_RCX, R_R10, OFF_OBJ_SLOTS);
            emit_test_rr(b, 1, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_E);
            emit_load32(b, R_R11, R_R10, OFF_OBJ_SLOT_COUNT);
            emit_cmp_r_imm(b, 0, R_R11, 1);
            slow_jcc(b, &fl, CC_L);
            emit_load32(b, R_RDX, R_RCX, 0); /* 无标签 8 字节槽 0：Boolean.value(int) */
            emit_test_rr(b, 0, R_RDX, R_RDX);
            emit_setcc(b, CC_NE, R_RDX);
            emit_alu_ri32(b, R_RDX, 0xff, 4);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_OBJ_GETCLASS) {
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_INSTANCE);
            slow_jcc(b, &fl, CC_NE);
            emit_load64(b, R_R8, R_R10, OFF_OBJ_INST_CLASS);
            emit_test_rr(b, 1, R_R8, R_R8);
            slow_jcc(b, &fl, CC_E);
            emit_cmp_mem_u8(b, R_R8, OFF_LC_IS_INET, 0);
            slow_jcc(b, &fl, CC_NE);
            emit_cmp_mem_u8(b, R_R8, OFF_LC_IS_STRING, 0);
            slow_jcc(b, &fl, CC_NE);
            emit_load32(b, R_RDX, R_R8, OFF_LC_CLASS_OBJ_H1);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            slow_jcc(b, &fl, CC_E);
            emit_sub_imm(b, 0, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_REF);
            emit_store32(b, R_R9, 8, R_RDX);
        } else if (vff == VFF_OBJ_HASHCODE) {
            uint32_t hj[6]; int hj_n = 0;
            /* 紧凑 String：优先取缓存，否则机器码计算并写回 native_fd */
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_STRING);
            uint32_t j_not_comp = emit_jcc_placeholder(b, CC_NE);
            emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_TEXT_OWNED);
            emit_alu_ri32(b, R_RAX, (int32_t)OBJ_FLAG_STR_ASCII, 4);
            emit_test_rr(b, 0, R_RAX, R_RAX);
            slow_jcc(b, &fl, CC_E);
            emit_load32(b, R_RDX, R_R10, OFF_OBJ_NATIVE_FD);
            emit_test_rr(b, 0, R_RDX, R_RDX);
            uint32_t j_h_cached = emit_jcc_placeholder(b, CC_NE);
            emit_load64(b, R_R8, R_R10, OFF_OBJ_TEXT);
            emit_test_rr(b, 1, R_R8, R_R8);
            slow_jcc(b, &fl, CC_E);
            emit_load32(b, R_RCX, R_R10, OFF_OBJ_LENGTH);
            emit_test_rr(b, 0, R_RCX, R_RCX);
            slow_jcc(b, &fl, CC_S);
            emit_mov_ri32(b, R_RDX, 0);
            emit_test_rr(b, 0, R_RCX, R_RCX);
            uint32_t j_h_zero = emit_jcc_placeholder(b, CC_E);
            uint32_t h_loop = b->len;
            emit_load_u8(b, R_R11, R_R8, 0);
            emit_imul_ri32_32(b, R_RDX, 31);
            emit_alu_rr(b, 0, 0x03u, R_RDX, R_R11);
            emit_add_imm(b, 1, R_R8, 1);
            emit_sub_imm(b, 0, R_RCX, 1);
            uint32_t j_h_back = emit_jcc_placeholder(b, CC_NE);
            patch_i32(b, j_h_back, (int32_t)((int64_t)h_loop - ((int64_t)j_h_back + 4)));
            emit_store32(b, R_R10, OFF_OBJ_NATIVE_FD, R_RDX);
            uint32_t h_cached_off = b->len;
            patch_i32(b, j_h_cached, (int32_t)((int64_t)h_cached_off - ((int64_t)j_h_cached + 4)));
            patch_i32(b, j_h_zero, (int32_t)((int64_t)h_cached_off - ((int64_t)j_h_zero + 4)));
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
            hj[hj_n++] = emit_jmp_placeholder(b);
            bind_here(b, j_not_comp);
            emit_cmp_mem_u8(b, R_R10, OFF_OBJ_KIND, OBJ_INSTANCE);
            uint32_t j_h_inst = emit_jcc_placeholder(b, CC_E);
            /* Class / Constructor / Field 使用身份哈希 handle+1 */
            emit_load_u8(b, R_RAX, R_R10, OFF_OBJ_KIND);
            emit_cmp_r_imm(b, 0, R_RAX, OBJ_CLASS);
            uint32_t j_h_id1 = emit_jcc_placeholder(b, CC_E);
            emit_cmp_r_imm(b, 0, R_RAX, OBJ_CONSTRUCTOR);
            uint32_t j_h_id2 = emit_jcc_placeholder(b, CC_E);
            emit_cmp_r_imm(b, 0, R_RAX, OBJ_FIELD);
            uint32_t j_h_id3 = emit_jcc_placeholder(b, CC_E);
            slow_jmp(b, &fl);
            uint32_t h_id_off = b->len;
            patch_i32(b, j_h_id1, (int32_t)((int64_t)h_id_off - ((int64_t)j_h_id1 + 4)));
            patch_i32(b, j_h_id2, (int32_t)((int64_t)h_id_off - ((int64_t)j_h_id2 + 4)));
            patch_i32(b, j_h_id3, (int32_t)((int64_t)h_id_off - ((int64_t)j_h_id3 + 4)));
            emit_mov_rr32(b, R_RDX, R_R8);
            emit_add_imm(b, 0, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
            hj[hj_n++] = emit_jmp_placeholder(b);
            bind_here(b, j_h_inst);
            emit_load64(b, R_R11, R_R10, OFF_OBJ_INST_CLASS);
            emit_test_rr(b, 1, R_R11, R_R11);
            slow_jcc(b, &fl, CC_E);
            emit_cmp_mem_u8(b, R_R11, OFF_LC_IS_INET, 0);
            slow_jcc(b, &fl, CC_NE);
            emit_cmp_mem_u8(b, R_R11, OFF_LC_IS_STRING, 0);
            uint32_t j_h_realstr = emit_jcc_placeholder(b, CC_NE);
            /* java/lang/Object 本身、或未覆写 hashCode 的普通实例：身份哈希 handle+1；
               hash_impl=0/2 交存根（0 由存根判定后会写成 1） */
            emit_cmp_mem_u8(b, R_R11, OFF_LC_IS_OBJECT_CLASS, 0);
            uint32_t j_h_oid = emit_jcc_placeholder(b, CC_NE);
            emit_load32(b, R_RAX, R_R11, OFF_LC_HASH_IMPL);
            emit_cmp_r_imm(b, 0, R_RAX, 1);
            uint32_t j_h_not1 = emit_jcc_placeholder(b, CC_NE);
            uint32_t h_inst_id_off = b->len;
            bind_here(b, j_h_oid);
            emit_mov_rr32(b, R_RDX, R_R8);
            emit_add_imm(b, 0, R_RDX, 1);
            emit_store_u8_imm(b, R_R9, 0, VAL_INT);
            emit_store32(b, R_R9, 8, R_RDX);
            hj[hj_n++] = emit_jmp_placeholder(b);
            uint32_t h_not1_off = b->len;
            patch_i32(b, j_h_not1, (int32_t)((int64_t)h_not1_off - ((int64_t)j_h_not1 + 4)));
            slow_jmp(b, &fl);
            /* 真实 String 实例：读取 hash 缓存槽，未计算则交存根 */
            bind_here(b, j_h_realstr);
            if (g_csit_str_hsi < 0) {
                slow_jmp(b, &fl);
            } else {
                emit_load64(b, R_RDX, R_R10, OFF_OBJ_SLOTS);
                emit_test_rr(b, 1, R_RDX, R_RDX);
                slow_jcc(b, &fl, CC_E);
                emit_load32(b, R_RCX, R_R10, OFF_OBJ_SLOT_COUNT);
                emit_cmp_r_imm(b, 0, R_RCX, g_csit_str_hsi + 1);
                slow_jcc(b, &fl, CC_L);
                emit_load32(b, R_RAX, R_RDX, g_csit_str_hsi * 8);
                emit_test_rr(b, 0, R_RAX, R_RAX);
                slow_jcc(b, &fl, CC_E);
                emit_store_u8_imm(b, R_R9, 0, VAL_INT);
                emit_store32(b, R_R9, 8, R_RAX);
                hj[hj_n++] = emit_jmp_placeholder(b);
            }
            uint32_t h_end = b->len;
            for (int hi = 0; hi < hj_n; hi++)
                patch_i32(b, hj[hi], (int32_t)((int64_t)h_end - ((int64_t)hj[hi] + 4)));
        } else {
            slow_jmp(b, &fl);
        }
    }
    if (need > 1) emit_sub_imm(b, 0, R_R15, need - 1);
    uint32_t succ = emit_jmp_placeholder(b);
    uint32_t fl_off = b->len;
    for (int i = 0; i < fl.n; i++)
        patch_i32(b, fl.off[i], (int32_t)((int64_t)fl_off - ((int64_t)fl.off[i] + 4)));
    return succ;
}

static int csit_str_call_owner(const char *o) {
    if (!o) return 0;
    return strcmp(o, "java/lang/String") == 0 ||
           strcmp(o, "java/lang/Object") == 0 ||
           strcmp(o, "java/lang/CharSequence") == 0 ||
           strcmp(o, "java/lang/Comparable") == 0;
}

static int csit_string_fast_kind_cp(const char *own, const char *name,
                                    const char *desc, int argc, uint8_t op) {
    if (!own || !name || !desc) return SF_NONE;
    if (op != 0xb6u && op != 0xb9u) return SF_NONE;
    if ((strcmp(own, "java/lang/String") == 0 || strcmp(own, "java/lang/Object") == 0 ||
         strcmp(own, "java/lang/CharSequence") == 0) &&
        argc == 0 && strcmp(name, "toString") == 0 &&
        strcmp(desc, "()Ljava/lang/String;") == 0)
        return SF_TOSTRING;
    /* Object 的虚调用（hashCode/equals/getClass）按接收者实际类型分派：
       String 与普通实例都可能出现，交给 vfb/object 快路径，不在 String 特化里抢先处理。 */
    if (strcmp(own, "java/lang/Object") == 0) return SF_NONE;
    if (!csit_str_call_owner(own)) return SF_NONE;
    if (argc == 0 && strcmp(desc, "()I") == 0) {
        if (strcmp(name, "length") == 0) return SF_LENGTH;
        if (strcmp(name, "hashCode") == 0) return SF_HASHCODE;
    }
    if (argc == 0 && strcmp(name, "isEmpty") == 0 && strcmp(desc, "()Z") == 0)
        return SF_ISEMPTY;
    if (strcmp(own, "java/lang/String") == 0) {
        if (argc == 0 && strcmp(name, "coder") == 0 && strcmp(desc, "()B") == 0)
            return SF_CODER;
        if (argc == 0 && strcmp(name, "isLatin1") == 0 && strcmp(desc, "()Z") == 0)
            return SF_ISLATIN1;
        if (strcmp(name, "indexOf") == 0) {
            if (argc == 1 && strcmp(desc, "(Ljava/lang/String;)I") == 0)
                return SF_INDEXOF_STR;
            if (argc == 2 && strcmp(desc, "(Ljava/lang/String;I)I") == 0)
                return SF_INDEXOF_STR_FROM;
            if (argc == 1 && strcmp(desc, "(I)I") == 0)
                return SF_INDEXOF_CHAR;
            if (argc == 2 && strcmp(desc, "(II)I") == 0)
                return SF_INDEXOF_CHAR_FROM;
        }
        if (argc == 1 && strcmp(name, "contains") == 0 &&
            strcmp(desc, "(Ljava/lang/CharSequence;)Z") == 0)
            return SF_CONTAINS;
        if (argc == 1 && strcmp(name, "startsWith") == 0 &&
            strcmp(desc, "(Ljava/lang/String;)Z") == 0)
            return SF_STARTSWITH1;
        if (argc == 2 && strcmp(name, "startsWith") == 0 &&
            strcmp(desc, "(Ljava/lang/String;I)Z") == 0)
            return SF_STARTSWITH2;
    }
    if (argc == 1 && strcmp(name, "charAt") == 0 && strcmp(desc, "(I)C") == 0)
        return SF_CHARAT;
    if (argc == 1 && strcmp(name, "equals") == 0 &&
        strcmp(desc, "(Ljava/lang/Object;)Z") == 0)
        return SF_EQUALS;
    return SF_NONE;
}

/* Object.hashCode / equals 的“类未覆写则按身份处理”快速判定，对应存根 object_method_dispatch。 */
static int csit_object_fast_kind_cp(const char *own, const char *name,
                                    const char *desc, int argc) {
    if (!own || !name || !desc || strcmp(own, "java/lang/Object") != 0) return 0;
    if (argc == 0 && strcmp(name, "hashCode") == 0 && strcmp(desc, "()I") == 0)
        return 1;
    if (argc == 1 && strcmp(name, "equals") == 0 &&
        strcmp(desc, "(Ljava/lang/Object;)Z") == 0)
        return 2;
    return 0;
}

static uint32_t emit_native_call_and_resume(X64Buf *b, uint32_t at, uint32_t next_pc) {
    emit_store32(b, R_R12, OFF_FRAME_SP, R_R15);
    emit_store32_imm(b, R_R12, OFF_FRAME_PC, (int32_t)next_pc);
    emit_store32_imm(b, R_RBX, OFF_VM_CUR_AT, (int32_t)at);
    emit_add_mem_imm32(b, R_RBX, OFF_VM_FRAME_COUNT, 1);
    emit_load64(b, R_RAX, R_R8, OFF_MI_CSIT_META);
    emit_load64(b, R_RAX, R_RAX, 0); /* CsitMethod.fn 为首字段 */
    emit_mov_rr64(b, R_RDX, R_RCX);  /* nf */
    emit_mov_rr64(b, R_RCX, R_RBX);  /* vm */
    emit_mov_ri32(b, R_R8, 0);       /* resume_rip = NULL（从字节码 0 开始） */
    emit_mov_rr64(b, R_R9, R_RBP);   /* preempt_on（序言存在 rbp） */
    emit_call_reg(b, R_RAX);

    emit_cmp_r_imm(b, 0, R_RAX, CSIT_RET_RET);
    uint32_t not_plain_ret = emit_jcc_placeholder(b, CC_NE);
    emit_load32_sxd(b, R_R15, R_R12, OFF_FRAME_SP); /* 重载调用者栈顶，原地继续 */
    uint32_t fast_end = emit_jmp_placeholder(b);
    bind_here(b, not_plain_ret);
    /* 子帧仍需解释/deopt：转成 CONT 让调度层重新读取栈顶帧（DEOPT 只对栈顶帧有效） */
    emit_cmp_r_imm(b, 0, R_RAX, CSIT_RET_DEOPT);
    uint32_t not_deopt = emit_jcc_placeholder(b, CC_NE);
    emit_mov_ri32(b, R_RAX, CSIT_RET_CONT);
    bind_here(b, not_deopt);
    emit_jmp_fix(b, FIX_EPILOGUE, 0);
    return fast_end;
}

/* 紧凑单态虚调用直路（P0）：调用点只做一次「接收者实际类 == ic_recv」比较，
   命中后直接用 ic_entry 调用已编译目标；任何不满足条件都跳到同一共享 C 存根。
   入参沿用直呼协议：r11 = CpMethodRes*，r15 = sp，r14 = stack base。 */
static uint32_t emit_compact_virt_site(X64Buf *b, CpMethodRes *mr, int op, int argc,
                                       uint32_t pc, uint32_t next_pc) {
    const int need = argc + 1;
    CsitSlowJmps slow;
    slow.n = 0;

    emit_mov_ri64(b, R_R11, (uint64_t)(uintptr_t)mr);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_STATE, 1);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_KIND, op == 0xb9 ? 3 : 0);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_FAST_TAG, 0);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_r_imm(b, 0, R_R15, need);
    slow_jcc(b, &slow, CC_L);

    /* 接收者槽 = stack[sp - 1 - argc] */
    emit_mov_rr64(b, R_RAX, R_R15);
    emit_sub_imm(b, 1, R_RAX, need);
    emit_shl_imm(b, 1, R_RAX, 4);
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14);
    emit_cmp_mem_u8(b, R_RAX, 0, VAL_REF);
    slow_jcc(b, &slow, CC_NE);
    emit_load32(b, R_RDX, R_RAX, 8);
    emit_inline_heap_get_slow(b, &slow); /* rax = Obj* */
    emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_INSTANCE);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_IS_FAKE, 0);
    slow_jcc(b, &slow, CC_NE);
    emit_load64(b, R_R9, R_RAX, OFF_OBJ_INST_CLASS);
    emit_test_rr(b, 1, R_R9, R_R9);
    slow_jcc(b, &slow, CC_E);
    /* 唯一的一次类比较：期望接收者类来自调用点缓存 */
    emit_load64(b, R_RCX, R_R11, OFF_CMR_IC_RECV);
    emit_alu_rr(b, 1, 0x3Bu, R_RCX, R_R9);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R9, OFF_LC_IS_INET, 0);
    slow_jcc(b, &slow, CC_NE);
    emit_load64(b, R_R8, R_R11, OFF_CMR_IC_M);
    emit_test_rr(b, 1, R_R8, R_R8);
    slow_jcc(b, &slow, CC_E);
    emit_load64(b, R_R9, R_R11, OFF_CMR_IC_DECL);
    emit_test_rr(b, 1, R_R9, R_R9);
    slow_jcc(b, &slow, CC_E);
    if (op != 0xb9) {
        emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
        slow_jcc(b, &slow, CC_NE);
    }
    emit_loadzx16(b, R_RAX, R_R8, OFF_MI_ACCESS);
    emit_test_eax_imm32(b, ACC_NATIVE | ACC_SYNCHRONIZED | ACC_ABSTRACT);
    slow_jcc(b, &slow, CC_NE);
    /* 目标可能在调用点编译之后才被 CSIT 编译：优先用 ic_entry，缺失时再从 ic_m 取入口。 */
    emit_load64(b, R_RAX, R_R11, OFF_CMR_IC_ENTRY);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    uint32_t have_entry = emit_jcc_placeholder(b, CC_NE);
    emit_cmp_mem_u8(b, R_R8, OFF_MI_CSIT_STATE, 1);
    slow_jcc(b, &slow, CC_NE);
    emit_load64(b, R_RAX, R_R8, OFF_MI_CSIT_META);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &slow, CC_E);
    emit_load64(b, R_RAX, R_RAX, 0);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &slow, CC_E);
    bind_here(b, have_entry);

    emit_inline_push_frame(b, argc, 1, pc, &slow);
    /* 直呼目标入口：优先 ic_entry，缺失时回退到 ic_m 的已编译入口。 */
    emit_store32(b, R_R12, OFF_FRAME_SP, R_R15);
    emit_store32_imm(b, R_R12, OFF_FRAME_PC, (int32_t)next_pc);
    emit_store32_imm(b, R_RBX, OFF_VM_CUR_AT, (int32_t)pc);
    emit_add_mem_imm32(b, R_RBX, OFF_VM_FRAME_COUNT, 1);
    emit_mov_ri64(b, R_RAX, (uint64_t)(uintptr_t)mr);
    emit_load64(b, R_R8, R_RAX, OFF_CMR_IC_M);
    emit_load64(b, R_RAX, R_RAX, OFF_CMR_IC_ENTRY);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    uint32_t have_entry2 = emit_jcc_placeholder(b, CC_NE);
    emit_load64(b, R_RAX, R_R8, OFF_MI_CSIT_META);
    emit_load64(b, R_RAX, R_RAX, 0);
    bind_here(b, have_entry2);
    emit_mov_rr64(b, R_RDX, R_RCX);  /* nf */
    emit_mov_rr64(b, R_RCX, R_RBX);  /* vm */
    emit_mov_ri32(b, R_R8, 0);       /* resume_rip = NULL */
    emit_mov_rr64(b, R_R9, R_RBP);   /* preempt_on */
    emit_call_reg(b, R_RAX);

    emit_cmp_r_imm(b, 0, R_RAX, CSIT_RET_RET);
    uint32_t not_plain_ret = emit_jcc_placeholder(b, CC_NE);
    emit_load32_sxd(b, R_R15, R_R12, OFF_FRAME_SP);
    uint32_t fast_end = emit_jmp_placeholder(b);
    bind_here(b, not_plain_ret);
    emit_cmp_r_imm(b, 0, R_RAX, CSIT_RET_DEOPT);
    uint32_t not_deopt = emit_jcc_placeholder(b, CC_NE);
    emit_mov_ri32(b, R_RAX, CSIT_RET_CONT);
    bind_here(b, not_deopt);
    emit_jmp_fix(b, FIX_EPILOGUE, 0);

    uint32_t slow_off = b->len;
    for (int si = 0; si < slow.n; si++) {
        patch_i32(b, slow.off[si],
                  (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
    }
    return fast_end;
}

/* 紧凑静态/特殊调用直路：运行期读 CpMethodRes，解析完成且目标已编译即可直呼。 */
static uint32_t emit_compact_direct_site(X64Buf *b, CpMethodRes *mr, int op, int argc,
                                         uint32_t pc, uint32_t next_pc) {
    const int has_this = (op == 0xb8) ? 0 : 1;
    const int need = argc + has_this;
    CsitSlowJmps slow;
    slow.n = 0;

    emit_mov_ri64(b, R_R11, (uint64_t)(uintptr_t)mr);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_STATE, 1);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_KIND, op == 0xb8 ? 2 : 1);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R11, OFF_CMR_FAST_TAG, 0);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_r_imm(b, 0, R_R15, need);
    slow_jcc(b, &slow, CC_L);
    emit_load64(b, R_R8, R_R11, OFF_CMR_M);
    emit_test_rr(b, 1, R_R8, R_R8);
    slow_jcc(b, &slow, CC_E);
    emit_load64(b, R_R9, R_R11, OFF_CMR_DECL);
    emit_test_rr(b, 1, R_R9, R_R9);
    slow_jcc(b, &slow, CC_E);
    emit_cmp_mem_i32(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
    slow_jcc(b, &slow, CC_NE);
    if (op == 0xb7) {
        emit_mov_rr64(b, R_RAX, R_R15);
        emit_sub_imm(b, 1, R_RAX, need);
        emit_shl_imm(b, 1, R_RAX, 4);
        emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14);
        emit_cmp_mem_u8(b, R_RAX, 0, VAL_REF);
        slow_jcc(b, &slow, CC_NE);
        emit_load64(b, R_RAX, R_R11, OFF_CMR_LC);
        emit_test_rr(b, 1, R_RAX, R_RAX);
        slow_jcc(b, &slow, CC_E);
        emit_cmp_mem_i32(b, R_RAX, OFF_LC_INIT_STATE, CL_INIT_DONE);
        slow_jcc(b, &slow, CC_NE);
    }
    emit_loadzx16(b, R_RAX, R_R8, OFF_MI_ACCESS);
    emit_test_eax_imm32(b, ACC_NATIVE | ACC_SYNCHRONIZED | ACC_ABSTRACT);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R8, OFF_MI_CSIT_STATE, 1);
    slow_jcc(b, &slow, CC_NE);
    emit_load64(b, R_RAX, R_R8, OFF_MI_CSIT_META);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &slow, CC_E);
    emit_load64(b, R_RAX, R_RAX, 0);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &slow, CC_E);

    emit_inline_push_frame(b, argc, has_this, pc, &slow);
    emit_store32(b, R_R12, OFF_FRAME_SP, R_R15);
    emit_store32_imm(b, R_R12, OFF_FRAME_PC, (int32_t)next_pc);
    emit_store32_imm(b, R_RBX, OFF_VM_CUR_AT, (int32_t)pc);
    emit_add_mem_imm32(b, R_RBX, OFF_VM_FRAME_COUNT, 1);
    emit_mov_ri64(b, R_R10, (uint64_t)(uintptr_t)mr);
    emit_load64(b, R_R8, R_R10, OFF_CMR_M);
    emit_load64(b, R_RAX, R_R8, OFF_MI_CSIT_META);
    emit_load64(b, R_RAX, R_RAX, 0);
    emit_mov_rr64(b, R_RDX, R_RCX);
    emit_mov_rr64(b, R_RCX, R_RBX);
    emit_mov_ri32(b, R_R8, 0);
    emit_mov_rr64(b, R_R9, R_RBP);
    emit_call_reg(b, R_RAX);

    emit_cmp_r_imm(b, 0, R_RAX, CSIT_RET_RET);
    uint32_t not_plain_ret = emit_jcc_placeholder(b, CC_NE);
    emit_load32_sxd(b, R_R15, R_R12, OFF_FRAME_SP);
    uint32_t fast_end = emit_jmp_placeholder(b);
    bind_here(b, not_plain_ret);
    emit_cmp_r_imm(b, 0, R_RAX, CSIT_RET_DEOPT);
    uint32_t not_deopt = emit_jcc_placeholder(b, CC_NE);
    emit_mov_ri32(b, R_RAX, CSIT_RET_CONT);
    bind_here(b, not_deopt);
    emit_jmp_fix(b, FIX_EPILOGUE, 0);

    uint32_t slow_off = b->len;
    for (int si = 0; si < slow.n; si++) {
        patch_i32(b, slow.off[si],
                  (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
    }
    return fast_end;
}



/* 内联退帧 return（caller 在机器码里直呼时无需回调度层）：
   把返回值写进调用者栈、frame_count--、返回 CSIT_RET_RET；不满足条件跳 slow 走原 C 辅助函数。 */
static void emit_inline_return_value(X64Buf *b, CsitSlowJmps *s) {
    emit_cmp_mem_i32(b, R_RBX, OFF_VM_FRAME_COUNT, 1);
    slow_jcc(b, s, CC_LE);                    /* 根帧：仍交 C（含 Result 打印） */
    emit_cmp_mem_i32(b, R_R12, OFF_FRAME_SYNC_HANDLE, 0);
    slow_jcc(b, s, CC_GE);                    /* 同步方法：交 C 释放监视器 */
    emit_load64(b, R_RAX, R_R12, OFF_FRAME_SYNC_CLASS);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, s, CC_NE);
    emit_cmp_r_imm(b, 0, R_R15, 1);
    slow_jcc(b, s, CC_L);                     /* 栈空：让 C 报错 */

    /* rax = &f->stack[sp-1] */
    emit_mov_rr64(b, R_RAX, R_R15);
    emit_sub_imm(b, 0, R_RAX, 1);
    emit_shl_imm(b, 1, R_RAX, 4);
    emit_alu_rr(b, 1, 0x03u, R_RAX, R_R14);
    /* rcx = caller = &vm->frames[frame_count-2]（此时栈顶仍是本帧） */
    emit_load32(b, R_RCX, R_RBX, OFF_VM_FRAME_COUNT);
    emit_sub_imm(b, 0, R_RCX, 2);
    emit_imul_ri32(b, R_RCX, (int32_t)sizeof(Frame));
    emit_alu_rr(b, 1, 0x03u, R_RCX, R_RBX);
    emit_add_imm(b, 1, R_RCX, OFF_VM_FRAMES);
    /* caller 栈未满 */
    emit_load32(b, R_RDX, R_RCX, OFF_FRAME_SP);
    emit_cmp_mem_r32(b, R_RDX, R_RCX, OFF_FRAME_STACK_CAP);
    slow_jcc(b, s, CC_AE);
    /* caller->stack[sp] = value */
    emit_load64(b, R_R9, R_RCX, OFF_FRAME_STACK);
    emit_mov_rr64(b, R_R10, R_RDX);
    emit_shl_imm(b, 1, R_R10, 4);
    emit_alu_rr(b, 1, 0x03u, R_R9, R_R10);
    emit_load64(b, R_R10, R_RAX, 0);
    emit_store64(b, R_R9, 0, R_R10);
    emit_load64(b, R_R10, R_RAX, 8);
    emit_store64(b, R_R9, 8, R_R10);
    emit_add_imm(b, 0, R_RDX, 1);
    emit_store32(b, R_RCX, OFF_FRAME_SP, R_RDX);
    emit_add_mem_imm32(b, R_RBX, OFF_VM_FRAME_COUNT, -1);
    emit_mov_ri32(b, R_RAX, (int32_t)CSIT_RET_RET);
    emit_jmp_fix(b, FIX_EPILOGUE, 0);
}

/* 同上，void 返回：只需要退帧 */
static void emit_inline_return_void(X64Buf *b, CsitSlowJmps *s) {
    emit_cmp_mem_i32(b, R_RBX, OFF_VM_FRAME_COUNT, 1);
    slow_jcc(b, s, CC_LE);
    emit_cmp_mem_i32(b, R_R12, OFF_FRAME_SYNC_HANDLE, 0);
    slow_jcc(b, s, CC_GE);
    emit_load64(b, R_RAX, R_R12, OFF_FRAME_SYNC_CLASS);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, s, CC_NE);
    emit_add_mem_imm32(b, R_RBX, OFF_VM_FRAME_COUNT, -1);
    emit_mov_ri32(b, R_RAX, (int32_t)CSIT_RET_RET);
    emit_jmp_fix(b, FIX_EPILOGUE, 0);
}

/* 计算单条字节码长度；非法/截断返回 0 */static uint32_t bc_insn_len(const uint8_t *code, uint32_t len, uint32_t pc) {
    uint8_t op = code[pc];
    switch (op) {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
        case 0x06: case 0x07: case 0x08: case 0x09: case 0x0a: case 0x0b:
        case 0x0c: case 0x0d: case 0x0e: case 0x0f:
        case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        case 0x1e: case 0x1f: case 0x20: case 0x21:
        case 0x22: case 0x23: case 0x24: case 0x25:
        case 0x26: case 0x27: case 0x28: case 0x29:
        case 0x2a: case 0x2b: case 0x2c: case 0x2d:
        case 0x2e: case 0x2f: case 0x30: case 0x31: case 0x32: case 0x33:
        case 0x34: case 0x35:
        case 0x3b: case 0x3c: case 0x3d: case 0x3e:
        case 0x3f: case 0x40: case 0x41: case 0x42:
        case 0x43: case 0x44: case 0x45: case 0x46:
        case 0x47: case 0x48: case 0x49: case 0x4a:
        case 0x4b: case 0x4c: case 0x4d: case 0x4e:
        case 0x4f: case 0x50: case 0x51: case 0x52: case 0x53: case 0x54:
        case 0x55: case 0x56:
        case 0x57: case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c:
        case 0x5d: case 0x5e: case 0x5f:
        case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65:
        case 0x66: case 0x67: case 0x68: case 0x69: case 0x6a: case 0x6b:
        case 0x6c: case 0x6d: case 0x6e: case 0x6f: case 0x70: case 0x71:
        case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d:
        case 0x7e: case 0x7f: case 0x80: case 0x81: case 0x82: case 0x83:
        case 0x85: case 0x86: case 0x87: case 0x88: case 0x89: case 0x8a:
        case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f: case 0x90:
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96:
        case 0x97: case 0x98:
        case 0xac: case 0xad: case 0xae: case 0xaf: case 0xb0: case 0xb1:
        case 0xbe: case 0xbf: case 0xc2: case 0xc3:
            return 1u;

        case 0x10: /* bipush */
        case 0x12: /* ldc */
        case 0x15: case 0x16: case 0x17: case 0x18: case 0x19:
        case 0x36: case 0x37: case 0x38: case 0x39: case 0x3a:
        case 0xa9: /* ret */
        case 0xbc: /* newarray */
            return (pc + 2u <= len) ? 2u : 0u;

        case 0x11: /* sipush */
        case 0x13: /* ldc_w */
        case 0x14: /* ldc2_w */
        case 0x84: /* iinc */
        case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e:
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4:
        case 0xa5: case 0xa6: case 0xa7: case 0xa8:
        case 0xb2: case 0xb3: case 0xb4: case 0xb5:
        case 0xb6: case 0xb7: case 0xb8:
        case 0xbb: case 0xbd: case 0xc0: case 0xc1:
        case 0xc6: case 0xc7:
            return (pc + 3u <= len) ? 3u : 0u;

        case 0xc5: /* multianewarray */
            return (pc + 4u <= len) ? 4u : 0u;

        case 0xb9: /* invokeinterface */
        case 0xba: /* invokedynamic */
        case 0xc8: /* goto_w */
        case 0xc9: /* jsr_w */
            return (pc + 5u <= len) ? 5u : 0u;

        case 0xc4: { /* wide */
            if (pc + 2u > len) return 0u;
            uint8_t wop = code[pc + 1u];
            if (wop == 0x84u) return (pc + 6u <= len) ? 6u : 0u;
            return (pc + 4u <= len) ? 4u : 0u;
        }
        case 0xaa: { /* tableswitch */
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            if (pc + 1u + pad + 12u > len) return 0u;
            const uint8_t *base = code + pc + 1u + pad;
            int32_t low = (int32_t)vm_u4(base + 4u);
            int32_t high = (int32_t)vm_u4(base + 8u);
            if (high < low) return 0u;
            uint64_t n = (uint64_t)((int64_t)high - (int64_t)low + 1);
            uint64_t total = 1ULL + pad + 12ULL + n * 4ULL;
            return (pc + total <= len) ? (uint32_t)total : 0u;
        }
        case 0xab: { /* lookupswitch */
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            if (pc + 1u + pad + 8u > len) return 0u;
            const uint8_t *base = code + pc + 1u + pad;
            int32_t npairs = (int32_t)vm_u4(base + 4u);
            if (npairs < 0) return 0u;
            uint64_t total = 1ULL + pad + 8ULL + (uint64_t)npairs * 8ULL;
            return (pc + total <= len) ? (uint32_t)total : 0u;
        }
        default:
            return 0u;
    }
}

/* ===== 基本块融合编译：值驻留寄存器 + 类型检查提到块入口 =====
 *
 * 只融合「栈自洽」的直线段：相对栈深度从 0 出发、过程中不为负、结束回到 0，
 * 且不含调用/访存/可能抛异常的指令。这样块内所有值都由本块自己产生，可以整体
 * 驻留寄存器；块首尾 sp 不变，于是逐条的 check_pop/check_push、栈槽地址计算、
 * 16 字节 Value 内存搬运全部消失，块内也不再需要任何 deopt 点。
 * 局部变量仍以内存为准（读=加载、写=存回），避免寄存器副本与内存槽产生别名歧义。
 * 入口对「读前未写」的局部槽做一次类型检查，任一失败就跳共享冷桩、由解释器从
 * pc0 重放整块 —— 与逐条发射的语义完全一致。关闭开关：CSG_CSIT_BLOCK=0。
 */

#define BK_MAXVAL  6
#define BK_MAXINS 48
#define BK_MAXLOC 10
#define BK_MAXG   (BK_MAXLOC * 2 + 4)

typedef struct {
    uint8_t kind;   /* VAL_INT / VAL_LONG */
    int8_t  reg;    /* >=0：驻留寄存器（池下标）；-1：立即数 */
    int8_t  home;   /* >=0：这份值就是 g_bk_prom[home] 的副本，只读用途可直接用原件 */
    int64_t imm;
} BkVal;

typedef struct {
    int16_t slot;
    uint8_t k;       /* 0 未知 / 1 INT / 2 LONG */
    uint8_t top;     /* 1：hi 槽已确认为 VAL_TOP，写回可省两条 */
    uint8_t guarded;
    int8_t  sreg;    /* >=0：g_bk_prom 下标，存着该槽当前值的副本 */
} BkLoc;

typedef struct {
    X64Buf   gb;     /* 入口守卫 */
    X64Buf   bb;     /* 块体 */
    BkVal    vs[BK_MAXVAL];
    int      vn;
    int32_t  rel;
    BkLoc    locs[BK_MAXLOC];
    int      locn;
    uint32_t gjp[BK_MAXG];
    int      gjn;
    int      used;   /* 寄存器池占用位图 */
    int      term;   /* 1：本条是终止分支，块到此结束 */
    int      fall;   /* 1：终止分支还有 fall-through（条件未取时继续下一条） */
    int32_t  jtarget;/* 终止分支的目标 pc */
    uint32_t backfix[8]; /* 回边 rel32 在 bb 中的偏移（守卫外提时回填到守卫之后） */
    int      backn;
    int      promn;  /* 已分配的影子寄存器个数 */
    int8_t   last_home; /* 上一次 bk_local_get 命中的影子下标（-1 表示没有） */
} BkSt;

#define BK_NPOOL 4
#define BK_MAXPROM 2
/* 值栈/临时值用的寄存器池 */
static const int g_bk_pool[BK_NPOOL] = { R_RAX, R_RCX, R_RDX, R_R8 };
/* 局部变量的影子寄存器：内存仍是唯一真相，这里只放副本，回边跨轮也不用重载 */
static const int g_bk_prom[BK_MAXPROM] = { R_R9, R_R10 };

static int csit_block_enabled(void) {
    static int on = -1;
    if (on < 0) {
        const char *s = getenv("CSG_CSIT_BLOCK");
        on = (!s || s[0] != '0') ? 1 : 0;
    }
    return on;
}

static int bk_reg_alloc(BkSt *s) {
    for (int i = 0; i < BK_NPOOL; i++) {
        if (!(s->used & (1 << i))) { s->used |= 1 << i; return i; }
    }
    return -1;
}

static void bk_reg_free(BkSt *s, int idx) {
    if (idx >= 0) s->used &= ~(1 << idx);
}

static int bk_push(BkSt *s, uint8_t kind, int reg, int64_t imm) {
    if (s->vn >= BK_MAXVAL) return 0;
    s->vs[s->vn].kind = kind;
    s->vs[s->vn].reg = (int8_t)reg;
    s->vs[s->vn].home = -1;
    s->vs[s->vn].imm = imm;
    s->vn++;
    s->rel += (kind == VAL_LONG) ? 2 : 1;
    return 1;
}

static int bk_pop(BkSt *s, BkVal *out) {
    if (s->vn <= 0) return 0;
    *out = s->vs[--s->vn];
    s->rel -= (out->kind == VAL_LONG) ? 2 : 1;
    return (s->rel >= 0) ? 1 : 0;
}

static BkLoc *bk_loc(BkSt *s, int slot) {
    for (int i = 0; i < s->locn; i++) {
        if (s->locs[i].slot == (int16_t)slot) return &s->locs[i];
    }
    if (s->locn >= BK_MAXLOC || s->gjn + 2 > BK_MAXG) return NULL;
    BkLoc *l = &s->locs[s->locn++];
    l->slot = (int16_t)slot;
    l->k = 0;
    l->top = 0;
    l->guarded = 0;
    l->sreg = -1;
    return l;
}

/* 入口守卫：&locals[slot] 的 kind 必须等于 want，否则跳共享冷桩 */
static void bk_guard_slot(BkSt *s, int slot, uint8_t want) {
    emit_cmp_mem_u8(&s->gb, R_R13, (int32_t)slot * 16, want);
    s->gjp[s->gjn++] = emit_jcc_placeholder(&s->gb, CC_NE);
}

/* [slot, slot+width) 与已记录槽重叠却类型不同 => 同槽换类型会破坏守卫假设，不融合 */
static int bk_slot_conflict(const BkSt *s, int slot, int width) {
    for (int i = 0; i < s->locn; i++) {
        if (s->locs[i].k == 0) continue;
        int b = (int)s->locs[i].slot;
        int w = (s->locs[i].k == 2u) ? 2 : 1;
        if (b < slot + width && slot < b + w && !(b == slot && w == width)) return 1;
    }
    return 0;
}

/* 跳转目标就是块首（循环回边）：记下它的 rel32 位置，稍后可改指守卫之后。
   回边（目标 <= 当前位置）走的是「抢占预算 sub/jg + 冷出口」序列，
   目标 fixup 不在最后一条，所以要向前找 target_id == pc0 的那一条。 */
static void bk_note_back(BkSt *s, uint32_t pc0) {
    if (s->backn >= 8) return;
    for (int i = (int)s->bb.fix_n - 1; i >= 0 && i >= (int)s->bb.fix_n - 4; i--) {
        X64Fixup *fx = &s->bb.fixups[i];
        if (fx->kind == FIX_BC_PC && fx->target_id == pc0) {
            s->backfix[s->backn++] = fx->patch_off;
            return;
        }
    }
}

/* 把局部槽读进寄存器（读前先按需加类型守卫） */
static int bk_local_get(BkSt *s, int slot, int want_long, int *out_reg) {
    BkLoc *l = bk_loc(s, slot);
    if (!l) return 0;
    if (bk_slot_conflict(s, slot, want_long ? 2 : 1)) return 0;
    if (l->k == 0) {
        l->k = want_long ? 2u : 1u;
        l->guarded = 1;
        bk_guard_slot(s, slot, want_long ? VAL_LONG : VAL_INT);
        if (want_long) {
            bk_guard_slot(s, slot + 1, VAL_TOP);
            l->top = 1;
        }
    } else if (l->k != (want_long ? 2u : 1u)) {
        return 0; /* 同槽按不同类型读：不融合 */
    }
    int r = bk_reg_alloc(s);
    if (r < 0) return 0;
    s->last_home = -1;
    if (l->sreg >= 0) {
        /* 影子寄存器里就是当前值：寄存器间搬一次，不再碰内存 */
        if (want_long) emit_mov_rr64(&s->bb, g_bk_pool[r], g_bk_prom[l->sreg]);
        else emit_mov_rr32(&s->bb, g_bk_pool[r], g_bk_prom[l->sreg]);
        s->last_home = l->sreg;
    } else if (s->promn < BK_MAXPROM) {
        /* 首次读：留一份影子副本。必须发射在块体内（首次读的位置），不能在守卫段：
           槽可能在本块前部已被 iinc/写入修改，守卫段在块体之前执行会拿到旧值。 */
        int k = s->promn++;
        s->last_home = (int8_t)k;
        l->sreg = (int8_t)k;
        if (want_long) emit_load64(&s->bb, g_bk_prom[k], R_R13, (int32_t)slot * 16 + 8);
        else emit_load32(&s->bb, g_bk_prom[k], R_R13, (int32_t)slot * 16 + 8);
        if (want_long) emit_mov_rr64(&s->bb, g_bk_pool[r], g_bk_prom[k]);
        else emit_mov_rr32(&s->bb, g_bk_pool[r], g_bk_prom[k]);
    } else if (want_long) {
        emit_load64(&s->bb, g_bk_pool[r], R_R13, (int32_t)slot * 16 + 8);
    } else {
        emit_load32(&s->bb, g_bk_pool[r], R_R13, (int32_t)slot * 16 + 8);
    }
    *out_reg = r;
    return 1;
}

/* 只读使用的寄存器：必须用值压入时快照下来的池寄存器。
   不能直接引用影子寄存器：栈上的值在压入后、使用前，局部槽可能又被 iinc/写回修改，
   影子会随之更新，拿它读栈值会读到新值（如 iload; iinc; ifle 的旧值比较）。
   池寄存器在压入时已拷好快照，天然不受后续写槽影响。 */
static int bk_rv(const BkVal *v) {
    return g_bk_pool[v->reg];
}

/* 把值写回局部槽（内存为准） */
static int bk_local_put(BkSt *s, int slot, int want_long, const BkVal *v) {
    if (v->kind != (want_long ? VAL_LONG : VAL_INT)) return 0;
    BkLoc *l = bk_loc(s, slot);
    if (!l) return 0;
    if (bk_slot_conflict(s, slot, want_long ? 2 : 1)) return 0;
    if (l->k != 0 && l->k != (want_long ? 2u : 1u)) return 0;
    int first = (l->k == 0);
    l->k = want_long ? 2u : 1u;
    if (want_long) {
        if (v->reg >= 0) {
            emit_store64(&s->bb, R_R13, (int32_t)slot * 16 + 8, g_bk_pool[v->reg]);
        } else {
            emit_mov_ri64(&s->bb, R_R11, (uint64_t)v->imm);
            emit_store64(&s->bb, R_R13, (int32_t)slot * 16 + 8, R_R11);
        }
        if (first || !l->top) {
            emit_store_u8_imm(&s->bb, R_R13, (int32_t)slot * 16, VAL_LONG);
            emit_store_u8_imm(&s->bb, R_R13, (int32_t)(slot + 1) * 16, VAL_TOP);
            emit_store32_imm(&s->bb, R_R13, (int32_t)(slot + 1) * 16 + 8, 0);
            l->top = 1;
        }
    } else {
        if (v->reg >= 0) emit_store32(&s->bb, R_R13, (int32_t)slot * 16 + 8, g_bk_pool[v->reg]);
        else emit_store32_imm(&s->bb, R_R13, (int32_t)slot * 16 + 8, (int32_t)v->imm);
        if (first) emit_store_u8_imm(&s->bb, R_R13, (int32_t)slot * 16, VAL_INT);
    }
    if (l->sreg >= 0) {
        if (v->reg >= 0) {
            if (want_long) emit_mov_rr64(&s->bb, g_bk_prom[l->sreg], g_bk_pool[v->reg]);
            else emit_mov_rr32(&s->bb, g_bk_prom[l->sreg], g_bk_pool[v->reg]);
        } else if (want_long) {
            emit_mov_ri64(&s->bb, g_bk_prom[l->sreg], (uint64_t)v->imm);
        } else {
            emit_mov_ri32(&s->bb, g_bk_prom[l->sreg], (int32_t)v->imm);
        }
    }
    return 1;
}

static uint8_t bk_cc_mirror(uint8_t cc) {
    switch (cc) {
        case CC_L:  return CC_G;
        case CC_G:  return CC_L;
        case CC_LE: return CC_GE;
        case CC_GE: return CC_LE;
        default:    return cc;
    }
}

static int bk_jump_target(const uint8_t *code, uint32_t pc, uint8_t op, int32_t *out) {
    if (op == 0xa7 || (op >= 0x99 && op <= 0xa6) || op == 0xc6 || op == 0xc7) {
        *out = (int32_t)pc + (int16_t)vm_u2(code + pc + 1);
        return 1;
    }
    if (op == 0xc8) {
        *out = (int32_t)pc + (int32_t)vm_u4(code + pc + 1);
        return 1;
    }
    return 0;
}

/* 整数二元运算：dst 寄存器就地累积，立即数操作数直接用 imm 形式 */
static int bk_binop(BkSt *s, uint8_t op) {
    int w64 = (op == 0x61 || op == 0x65 || op == 0x69);
    BkVal b, a;
    if (!bk_pop(s, &b) || !bk_pop(s, &a)) return 0;
    if (a.kind != b.kind || a.kind != (w64 ? VAL_LONG : VAL_INT)) return 0;

    if (a.reg < 0 && b.reg < 0) {
        /* 双立即数：编译期折叠（用无符号运算避开有符号溢出 UB） */
        int64_t r = 0;
        if (w64) {
            uint64_t x = (uint64_t)a.imm, y = (uint64_t)b.imm;
            r = (int64_t)(op == 0x61 ? x + y : (op == 0x65 ? x - y : x * y));
        } else {
            uint32_t x = (uint32_t)a.imm, y = (uint32_t)b.imm;
            r = (int64_t)(int32_t)(op == 0x60 ? x + y : (op == 0x64 ? x - y : x * y));
        }
        return bk_push(s, a.kind, -1, r);
    }

    int dst = -1, src = -1;
    int32_t imm = 0;
    int64_t immv = 0;
    int has_imm = 0;
    int commutative = (op == 0x60 || op == 0x68 || op == 0x61 || op == 0x69);
    if (a.reg >= 0) {
        dst = a.reg;
        if (b.reg >= 0) src = b.reg;
        else { immv = b.imm; has_imm = 1; }
    } else if (commutative) {
        dst = b.reg;
        immv = a.imm;
        has_imm = 1;
    } else {
        /* a 是立即数、b 在寄存器（sub）：借一个新寄存器装 a，再减 b */
        int r = bk_reg_alloc(s);
        if (r < 0) return 0;
        if (w64) emit_mov_ri64(&s->bb, g_bk_pool[r], (uint64_t)a.imm);
        else emit_mov_ri32(&s->bb, g_bk_pool[r], (int32_t)a.imm);
        dst = r;
        src = b.reg;
    }
    /* 立即数形式只覆盖 int32：64 位且常量超出范围时改用寄存器装载，避免截断 */
    if (has_imm) {
        if (w64 && (int64_t)(int32_t)immv != immv) {
            int r = bk_reg_alloc(s);
            if (r < 0) return 0;
            emit_mov_ri64(&s->bb, g_bk_pool[r], (uint64_t)immv);
            src = r;
            has_imm = 0;
        } else {
            imm = (int32_t)immv;
        }
    }
    uint8_t rd = (uint8_t)g_bk_pool[dst];
    uint8_t rs = (src >= 0) ? (uint8_t)g_bk_pool[src] : 0;
    if (src >= 0) bk_reg_free(s, src);
    switch (op) {
        case 0x60: case 0x61: /* iadd / ladd */
            if (has_imm) emit_add_imm(&s->bb, w64, rd, imm);
            else emit_alu_rr(&s->bb, w64, 0x03u, rd, rs);
            break;
        case 0x64: case 0x65: /* isub / lsub */
            if (has_imm) emit_sub_imm(&s->bb, w64, rd, imm);
            else emit_alu_rr(&s->bb, w64, 0x2Bu, rd, rs);
            break;
        case 0x68: /* imul */
            if (has_imm) emit_imul_ri32_32(&s->bb, rd, imm);
            else emit_imul_rr(&s->bb, 0, rd, rs);
            break;
        case 0x69: /* lmul */
            if (has_imm) emit_imul_ri32(&s->bb, rd, imm);
            else emit_imul_rr(&s->bb, 1, rd, rs);
            break;
        case 0x7e: /* iand */
            if (has_imm) emit_alu_ri32(&s->bb, rd, imm, 4);
            else emit_alu_rr(&s->bb, 0, 0x23u, rd, rs);
            break;
        case 0x80: /* ior */
            if (has_imm) emit_alu_ri32(&s->bb, rd, imm, 1);
            else emit_alu_rr(&s->bb, 0, 0x0Bu, rd, rs);
            break;
        case 0x82: /* ixor */
            if (has_imm) emit_alu_ri32(&s->bb, rd, imm, 6);
            else emit_alu_rr(&s->bb, 0, 0x33u, rd, rs);
            break;
        default:
            return 0;
    }
    return bk_push(s, w64 ? VAL_LONG : VAL_INT, dst, 0);
}

/* 单条字节码的融合尝试：1 = 成功（s->term 表示块到此结束），0 = 不支持 */
static int bk_step(BkSt *s, const MethodInfo *m, ClassFile *cf,
                   const uint8_t *code, uint32_t bc_len, uint32_t pc, uint32_t pc0) {
    uint8_t op = code[pc];
    int32_t tgt = 0;
    s->term = 0;

    if (op == 0x00) return 1; /* nop */

    /* ---- 常量 ---- */
    if (op >= 0x02 && op <= 0x08) return bk_push(s, VAL_INT, -1, (int64_t)((int)op - 3));
    if (op == 0x09 || op == 0x0a) return bk_push(s, VAL_LONG, -1, (int64_t)(op - 0x09));
    if (op == 0x10) return bk_push(s, VAL_INT, -1, (int64_t)(int8_t)code[pc + 1]);
    if (op == 0x11) return bk_push(s, VAL_INT, -1, (int64_t)(int16_t)vm_u2(code + pc + 1));
    if (op == 0x12 || op == 0x13) {
        uint16_t idx = (op == 0x12u) ? (uint16_t)code[pc + 1u] : (uint16_t)vm_u2(code + pc + 1u);
        if (idx == 0 || idx >= cf->cp_count) return 0;
        CpEntry *e = &cf->cp[idx];
        if (e->tag != 3u) return 0;
        int32_t iv = (int32_t)(((uint32_t)e->u.integer.hi << 16) | (uint32_t)e->u.integer.lo);
        return bk_push(s, VAL_INT, -1, iv);
    }
    if (op == 0x14) {
        uint16_t idx = (uint16_t)vm_u2(code + pc + 1u);
        if (idx == 0 || idx >= cf->cp_count) return 0;
        CpEntry *e = &cf->cp[idx];
        if (e->tag != 5u) return 0;
        uint64_t bits = ((uint64_t)e->u.lval.hi << 32) | (uint64_t)e->u.lval.lo;
        return bk_push(s, VAL_LONG, -1, (int64_t)bits);
    }

    /* ---- 局部变量装载 ---- */
    if (op == 0x15 || (op >= 0x1a && op <= 0x1d)) {
        int slot = (op == 0x15u) ? (int)code[pc + 1] : (int)(op - 0x1a);
        if (slot >= m->max_locals) return 0;
        int r = -1;
        if (!bk_local_get(s, slot, 0, &r)) return 0;
        if (!bk_push(s, VAL_INT, r, 0)) return 0;
        s->vs[s->vn - 1].home = (int8_t)s->last_home;
        return 1;
    }
    if (op == 0x16 || (op >= 0x1e && op <= 0x21)) {
        int slot = (op == 0x16u) ? (int)code[pc + 1] : (int)(op - 0x1e);
        if (slot + 1 >= m->max_locals) return 0;
        int r = -1;
        if (!bk_local_get(s, slot, 1, &r)) return 0;
        if (!bk_push(s, VAL_LONG, r, 0)) return 0;
        s->vs[s->vn - 1].home = (int8_t)s->last_home;
        return 1;
    }

    /* ---- 局部变量存回 ---- */
    if (op == 0x36 || (op >= 0x3b && op <= 0x3e)) {
        int slot = (op == 0x36u) ? (int)code[pc + 1] : (int)(op - 0x3b);
        if (slot >= m->max_locals) return 0;
        BkVal v;
        if (!bk_pop(s, &v)) return 0;
        bk_reg_free(s, v.reg);
        return bk_local_put(s, slot, 0, &v);
    }
    if (op == 0x37 || (op >= 0x3f && op <= 0x42)) {
        int slot = (op == 0x37u) ? (int)code[pc + 1] : (int)(op - 0x3f);
        if (slot + 1 >= m->max_locals) return 0;
        BkVal v;
        if (!bk_pop(s, &v)) return 0;
        bk_reg_free(s, v.reg);
        return bk_local_put(s, slot, 1, &v);
    }

    /* ---- 整数二元运算 ---- */
    if (op == 0x60 || op == 0x64 || op == 0x68 || op == 0x7e || op == 0x80 || op == 0x82 ||
        op == 0x61 || op == 0x65 || op == 0x69) {
        return bk_binop(s, op);
    }

    /* ---- 移位（计数取 CL，只支持立即数计数或计数已在 RCX） ---- */
    if (op == 0x78 || op == 0x7a || op == 0x7c) {
        BkVal cnt, v;
        if (!bk_pop(s, &cnt) || !bk_pop(s, &v)) return 0;
        if (v.kind != VAL_INT || cnt.kind != VAL_INT || v.reg < 0) return 0;
        uint8_t ext = (op == 0x78u) ? 4u : (op == 0x7Au ? 7u : 5u);
        if (cnt.reg < 0) {
            uint8_t sh = (uint8_t)(cnt.imm & 31);
            if (ext == 4u) emit_shl_imm(&s->bb, 0, g_bk_pool[v.reg], sh);
            else if (ext == 7u) emit_sar_imm32(&s->bb, g_bk_pool[v.reg], sh);
            else emit_shr_imm32(&s->bb, g_bk_pool[v.reg], sh);
        } else {
            if (g_bk_pool[cnt.reg] != R_RCX) return 0;
            bk_reg_free(s, cnt.reg);
            emit_shift_cl(&s->bb, 0, ext, g_bk_pool[v.reg]);
        }
        return bk_push(s, VAL_INT, v.reg, 0);
    }

    /* ---- i2l / l2i ---- */
    if (op == 0x85 || op == 0x88) {
        BkVal v;
        if (!bk_pop(s, &v)) return 0;
        if (v.kind != (op == 0x85u ? VAL_INT : VAL_LONG) || v.reg < 0) return 0;
        if (op == 0x85u) emit_movsxd_rr(&s->bb, g_bk_pool[v.reg], bk_rv(&v));
        return bk_push(s, op == 0x85u ? VAL_LONG : VAL_INT, v.reg, 0);
    }

    /* ---- iinc ---- */
    if (op == 0x84) {
        int slot = (int)code[pc + 1];
        int8_t delta = (int8_t)code[pc + 2];
        if (slot >= m->max_locals) return 0;
        BkLoc *l = bk_loc(s, slot);
        if (!l) return 0;
        if (bk_slot_conflict(s, slot, 1)) return 0;
        if (l->k == 0) {
            l->k = 1; l->guarded = 1;
            bk_guard_slot(s, slot, VAL_INT);
        } else if (l->k != 1) {
            return 0;
        }
        emit_add_mem_imm32(&s->bb, R_R13, (int32_t)slot * 16 + 8, delta);
        if (l->sreg >= 0) emit_add_imm(&s->bb, 0, g_bk_prom[l->sreg], delta);
        return 1;
    }

    /* ---- 条件分支（块终止指令） ---- */
    if (op >= 0x9f && op <= 0xa4) { /* if_icmpXX */
        BkVal b, a;
        if (!bk_pop(s, &b) || !bk_pop(s, &a)) return 0;
        if (a.kind != VAL_INT || b.kind != VAL_INT) return 0;
        if (!bk_jump_target(code, pc, op, &tgt)) return 0;
        if (tgt < 0 || (uint32_t)tgt >= bc_len) return 0;
        uint8_t cc = CC_E;
        switch (op) {
            case 0x9f: cc = CC_E; break;
            case 0xa0: cc = CC_NE; break;
            case 0xa1: cc = CC_L; break;
            case 0xa2: cc = CC_GE; break;
            case 0xa3: cc = CC_G; break;
            default:   cc = CC_LE; break;
        }
        if (a.reg < 0 && b.reg < 0) {
            int64_t av = a.imm, bv = b.imm;
            int taken = 0;
            switch (op) {
                case 0x9f: taken = (av == bv); break;
                case 0xa0: taken = (av != bv); break;
                case 0xa1: taken = (av < bv); break;
                case 0xa2: taken = (av >= bv); break;
                case 0xa3: taken = (av > bv); break;
                default:   taken = (av <= bv); break;
            }
            if (taken) emit_bc_uncond_jump(&s->bb, pc, (uint32_t)tgt);
        } else if (a.reg >= 0 && b.reg >= 0) {
            emit_alu_rr(&s->bb, 0, 0x3Bu, g_bk_pool[a.reg], g_bk_pool[b.reg]);
            emit_bc_cond_jump(&s->bb, cc, pc, (uint32_t)tgt);
        } else if (a.reg >= 0) {
            emit_cmp_r_imm(&s->bb, 0, bk_rv(&a), (int32_t)b.imm);
            emit_bc_cond_jump(&s->bb, cc, pc, (uint32_t)tgt);
        } else {
            emit_cmp_r_imm(&s->bb, 0, bk_rv(&b), (int32_t)a.imm);
            emit_bc_cond_jump(&s->bb, bk_cc_mirror(cc), pc, (uint32_t)tgt);
        }
        bk_reg_free(s, a.reg);
        bk_reg_free(s, b.reg);
        if (s->rel == 0 && tgt == (int32_t)pc0) bk_note_back(s, pc0);
        s->term = 1;
        s->fall = 1;
        s->jtarget = tgt;
        return 1;
    }
    if (op >= 0x99 && op <= 0x9e) { /* ifeq..ifle */
        BkVal v;
        if (!bk_pop(s, &v)) return 0;
        if (v.kind != VAL_INT) return 0;
        if (!bk_jump_target(code, pc, op, &tgt)) return 0;
        if (tgt < 0 || (uint32_t)tgt >= bc_len) return 0;
        uint8_t cc = CC_E;
        switch (op) {
            case 0x99: cc = CC_E; break;
            case 0x9a: cc = CC_NE; break;
            case 0x9b: cc = CC_L; break;
            case 0x9c: cc = CC_GE; break;
            case 0x9d: cc = CC_G; break;
            default:   cc = CC_LE; break;
        }
        if (v.reg < 0) {
            int64_t iv = v.imm;
            int taken = 0;
            switch (op) {
                case 0x99: taken = (iv == 0); break;
                case 0x9a: taken = (iv != 0); break;
                case 0x9b: taken = (iv < 0); break;
                case 0x9c: taken = (iv >= 0); break;
                case 0x9d: taken = (iv > 0); break;
                default:   taken = (iv <= 0); break;
            }
            if (taken) emit_bc_uncond_jump(&s->bb, pc, (uint32_t)tgt);
        } else {
            emit_cmp_r_imm(&s->bb, 0, bk_rv(&v), 0);
            emit_bc_cond_jump(&s->bb, cc, pc, (uint32_t)tgt);
        }
        bk_reg_free(s, v.reg);
        if (s->rel == 0 && tgt == (int32_t)pc0) bk_note_back(s, pc0);
        s->term = 1;
        s->fall = 1;
        s->jtarget = tgt;
        return 1;
    }

    /* ---- 无条件跳转（块终止指令） ---- */
    if (op == 0xa7 || op == 0xc8) {
        if (!bk_jump_target(code, pc, op, &tgt)) return 0;
        if (tgt < 0 || (uint32_t)tgt >= bc_len) return 0;
        emit_bc_uncond_jump(&s->bb, pc, (uint32_t)tgt);
        if (s->rel == 0 && tgt == (int32_t)pc0) bk_note_back(s, pc0);
        s->term = 2;
        s->jtarget = tgt;
        return 1;
    }
    return 0;
}

/* 把 src 整段字节码与它的回填项搬到 dst 尾部（回填偏移随基址平移） */
static int x64_append(X64Buf *dst, X64Buf *src) {
    if (src->oom) return 0;
    if (src->len == 0) return 1;
    if (!x64_reserve(dst, src->len)) return 0;
    uint32_t base = dst->len;
    memcpy(dst->data + base, src->data, src->len);
    dst->len += src->len;
    for (uint32_t i = 0; i < src->fix_n; i++) {
        add_fixup(dst, src->fixups[i].kind, src->fixups[i].patch_off + base,
                  src->fixups[i].target_id);
    }
    return dst->oom ? 0 : 1;
}

/* 把 gb/bb 拼进 dst，并把守卫的 jcc 回填到共享冷桩（mov ecx,pc0; jmp L_deopt） */
static int bk_splice(X64Buf *dst, BkSt *s, uint32_t pc0) {
    uint32_t base_g = dst->len;
    if (!x64_append(dst, &s->gb)) return 0;
    if (!x64_append(dst, &s->bb)) return 0;
    /* 回边改指守卫之后：循环体每轮不再重复做类型守卫 */
    for (int k = 0; k < s->backn; k++) {
        uint32_t off = base_g + s->gb.len + s->backfix[k];
        patch_i32(dst, off, -(int32_t)s->backfix[k] - 4);
    }
    uint32_t stub = dst->len;
    if (s->gjn > 0) {
        X64Buf sb;
        x64_init(&sb, 32);
        emit_deopt_at(&sb, pc0);
        int ok = x64_append(dst, &sb);
        x64_free(&sb);
        if (!ok) return 0;
    }
    for (int i = 0; i < s->gjn; i++) {
        uint32_t off = base_g + s->gjp[i];
        patch_i32(dst, off, (int32_t)((int64_t)stub - ((int64_t)off + 4)));
    }
    return 1;
}

static void bk_state_free(BkSt *s) {
    x64_free(&s->gb);
    x64_free(&s->bb);
}

/* 从 pc0 尝试融合一个基本块；成功返回 1 并通过 out_end 给出下一个字节码 pc */
static int emit_block_super(X64Buf *dst, const MethodInfo *m, ClassFile *cf,
                            const uint8_t *code, uint32_t bc_len, uint32_t pc0,
                            const uint8_t *bstart, const uint8_t *hard,
                            uint32_t *out_end) {
    BkSt st;
    memset(&st, 0, sizeof(st));
    x64_init(&st.gb, 256);
    x64_init(&st.bb, 512);
    if (st.gb.oom || st.bb.oom) { bk_state_free(&st); return 0; }

    uint32_t pc = pc0;
    int ops = 0;
    int relpeak = 0;
    int soft_ok = 0; /* 刚内联完一条条件分支，允许越过「分支之后」这个软边界 */

    while (pc < bc_len) {
        if (pc != pc0 && bstart[pc] && !(soft_ok && hard && !hard[pc])) break;
        soft_ok = 0;
        uint32_t ilen = bc_insn_len(code, bc_len, pc);
        if (!ilen || ops >= BK_MAXINS || (pc - pc0) > 512u) break;

        uint32_t gb0 = st.gb.len, bb0 = st.bb.len;
        int gjn0 = st.gjn, vn0 = st.vn, used0 = st.used;
        int32_t rel0 = st.rel;

        if (!bk_step(&st, m, cf, code, bc_len, pc, pc0)) {
            st.gb.len = gb0;
            st.bb.len = bb0;
            st.gjn = gjn0;
            st.vn = vn0;
            st.used = used0;
            st.rel = rel0;
            break;
        }
        if (st.rel > relpeak) relpeak = st.rel;
        ops++;
        uint32_t next = pc + ilen;
        if (st.term == 2) { pc = next; break; }  /* 无条件跳转：块到此结束 */
        if (st.term == 1) {
            /* 条件分支：目标是块首（循环回边）或块外（出口）时可以留在块内，
               继续往下收集；落在块内部（含刚发射的这条之内）就只能放弃。 */
            if (st.jtarget > (int32_t)pc0 && st.jtarget < (int32_t)next) {
                st.gb.len = gb0;
                st.bb.len = bb0;
                st.gjn = gjn0;
                st.vn = vn0;
                st.used = used0;
                st.rel = rel0;
                break;
            }
            st.term = 0;
            pc = next;
            soft_ok = 1;
            continue;
        }
        pc = next;
    }

    int fused = 0;
    if (ops >= 2 && st.rel == 0 && !st.gb.oom && !st.bb.oom && st.bb.len > 0) {
        /* 除无条件跳转外，块尾必须显式跳到下一条字节码：紧接块体的是冷桩，
           顺势落进去会在解释器里把已经执行过的块体重放一遍 */
        if ((!st.term || st.fall) && pc < bc_len) emit_jmp_fix(&st.bb, FIX_BC_PC, pc);
        if (st.backn > 0 && st.gb.len > 0) {
            /* 回边不再走原 fixup（改为直接落到守卫之后） */
            uint32_t w = 0;
            for (uint32_t i = 0; i < st.bb.fix_n; i++) {
                int drop = 0;
                for (int k = 0; k < st.backn; k++)
                    if (st.bb.fixups[i].patch_off == st.backfix[k]) { drop = 1; break; }
                if (!drop) st.bb.fixups[w++] = st.bb.fixups[i];
            }
            st.bb.fix_n = w;
        } else if (st.gb.len == 0) {
            st.backn = 0;
        }
        if (bk_splice(dst, &st, pc0)) {
            *out_end = pc;
            fused = 1;
        }
    }
    bk_state_free(&st);
    return fused;
}

/* ===== 编译期操作数栈深度分析 =====
 * 仅计算每个字节码 pc 处的操作数栈槽深（long/double 占 2 槽），用于消除逐条
 * check_pop/check_push 的运行期比较和 deopt 分支。遇到不支持/不一致/非法字节码
 * 时整体返回 NULL，调用方保持旧的运行期检查语义。 */
static int bc_desc_slots(const char *desc, int *out_params, int *out_ret) {
    if (!desc || desc[0] != '(') return 0;
    int params = 0;
    const char *s = desc + 1;
    while (*s && *s != ')') {
        if (*s == '[') {
            while (*s == '[') s++;
            if (*s == 'L') {
                while (*s && *s != ';') s++;
                if (*s == ';') s++;
            } else if (*s) {
                s++;
            }
            params += 1;
        } else if (*s == 'L') {
            while (*s && *s != ';') s++;
            if (*s == ';') s++;
            params += 1;
        } else {
            params += (*s == 'J' || *s == 'D') ? 2 : 1;
            s++;
        }
    }
    if (*s != ')') return 0;
    s++;
    int ret = 0;
    if (*s == 'V') ret = 0;
    else if (*s == 'J' || *s == 'D') ret = 2;
    else ret = 1;
    *out_params = params;
    *out_ret = ret;
    return 1;
}

static const char *bc_cp_desc(const ClassFile *cf, uint16_t idx) {
    if (!cf || !cf->cp || idx == 0 || idx >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[idx];
    if (e->tag != 9 && e->tag != 10 && e->tag != 11 &&
        e->tag != 17 && e->tag != 18) return NULL;
    uint16_t ni = e->u.ref.name_and_type_index;
    if (ni == 0 || ni >= cf->cp_count || cf->cp[ni].tag != 12) return NULL;
    return cf_utf8(cf, cf->cp[ni].u.nat.desc_index);
}

static int bc_field_slots(const char *desc) {
    if (!desc || !desc[0]) return -1;
    return (desc[0] == 'J' || desc[0] == 'D') ? 2 : 1;
}

/* 成功返回 1 并给出 pop/push 槽数；不支持或非法返回 0。 */
static int bc_stack_fx(const ClassFile *cf, const uint8_t *code, uint32_t len,
                       uint32_t pc, uint8_t op, int *out_pop, int *out_push) {
    int pop = 0, push = 0;
    switch (op) {
        case 0x00: break;
        case 0x01: push = 1; break;
        case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
            push = 1; break;
        case 0x09: case 0x0a: push = 2; break;
        case 0x0b: case 0x0c: case 0x0d: push = 1; break;
        case 0x0e: case 0x0f: push = 2; break;
        case 0x10: case 0x11: push = 1; break;
        case 0x12: case 0x13: {
            uint16_t idx = (op == 0x12u) ? (uint16_t)code[pc + 1u] : vm_u2(code + pc + 1u);
            if (!cf || !cf->cp || idx == 0 || idx >= cf->cp_count) return 0;
            uint8_t tag = cf->cp[idx].tag;
            if (tag == 5 || tag == 6) push = 2;
            else if (tag == 17 || tag == 18) {
                const char *d = bc_cp_desc(cf, idx);
                if (!d) return 0;
                if (d[0] != 'L' && d[0] != '[') {
                    push = (d[0] == 'J' || d[0] == 'D') ? 2 : 1;
                } else push = 1;
            } else push = 1;
            break;
        }
        case 0x14: push = 2; break;
        case 0x15: case 0x17: case 0x19: push = 1; break;
        case 0x16: case 0x18: push = 2; break;
        case 0x1a: case 0x1b: case 0x1c: case 0x1d: push = 1; break;
        case 0x1e: case 0x1f: case 0x20: case 0x21: push = 2; break;
        case 0x22: case 0x23: case 0x24: case 0x25: push = 1; break;
        case 0x26: case 0x27: case 0x28: case 0x29: push = 2; break;
        case 0x2a: case 0x2b: case 0x2c: case 0x2d: push = 1; break;
        case 0x2e: case 0x30: case 0x32: case 0x33: case 0x34: case 0x35:
            pop = 2; push = 1; break;
        case 0x2f: case 0x31: pop = 2; push = 2; break;
        case 0x36: case 0x38: case 0x3a: pop = 1; break;
        case 0x37: case 0x39: pop = 2; break;
        case 0x3b: case 0x3c: case 0x3d: case 0x3e: pop = 1; break;
        case 0x3f: case 0x40: case 0x41: case 0x42: pop = 2; break;
        case 0x43: case 0x44: case 0x45: case 0x46: pop = 1; break;
        case 0x47: case 0x48: case 0x49: case 0x4a: pop = 2; break;
        case 0x4b: case 0x4c: case 0x4d: case 0x4e: pop = 1; break;
        case 0x4f: case 0x51: case 0x53: case 0x54: case 0x55: case 0x56:
            pop = 3; break;
        case 0x50: case 0x52: pop = 4; break;
        case 0x57: pop = 1; break;
        case 0x58: pop = 2; break;
        case 0x59: pop = 1; push = 2; break;
        case 0x5a: pop = 2; push = 3; break;
        case 0x5b: pop = 3; push = 4; break;
        case 0x5c: pop = 2; push = 4; break;
        case 0x5d: pop = 3; push = 5; break;
        case 0x5e: pop = 4; push = 6; break;
        case 0x5f: pop = 2; push = 2; break;
        case 0x60: case 0x62: case 0x64: case 0x66: case 0x68: case 0x6a:
        case 0x6c: case 0x6e: case 0x70: case 0x72:
        case 0x78: case 0x7a: case 0x7c: case 0x7e: case 0x80: case 0x82:
            pop = 2; push = 1; break;
        case 0x61: case 0x63: case 0x65: case 0x67: case 0x69: case 0x6b:
        case 0x6d: case 0x6f: case 0x71: case 0x73:
            pop = 4; push = 2; break;
        case 0x74: case 0x76: break;
        case 0x75: case 0x77: pop = 2; push = 2; break;
        case 0x79: case 0x7b: case 0x7d:
            pop = 3; push = 2; break;
        case 0x7f: case 0x81: case 0x83:
            pop = 4; push = 2; break;
        case 0x84: break;
        case 0x85: case 0x87: case 0x8c: case 0x8d: pop = 1; push = 2; break;
        case 0x86: case 0x8b: case 0x91: case 0x92: case 0x93: pop = 1; push = 1; break;
        case 0x88: case 0x89: case 0x8e: case 0x90: pop = 2; push = 1; break;
        case 0x8a: case 0x8f: pop = 2; push = 2; break;
        case 0x94: case 0x97: case 0x98: pop = 4; push = 1; break;
        case 0x95: case 0x96: pop = 2; push = 1; break;
        case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e:
        case 0xc6: case 0xc7: pop = 1; break;
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4:
        case 0xa5: case 0xa6: pop = 2; break;
        case 0xa7: case 0xc8: break;
        case 0xaa: case 0xab: pop = 1; break;
        case 0xac: case 0xae: case 0xb0: pop = 1; break;
        case 0xad: case 0xaf: pop = 2; break;
        case 0xb1: break;
        case 0xb2: case 0xb3: case 0xb4: case 0xb5: {
            uint16_t idx = vm_u2(code + pc + 1u);
            int fs = bc_field_slots(bc_cp_desc(cf, idx));
            if (fs < 0) return 0;
            if (op == 0xb2u) push = fs;
            else if (op == 0xb3u) pop = fs;
            else if (op == 0xb4u) { pop = 1; push = fs; }
            else pop = 1 + fs;
            break;
        }
        case 0xb6: case 0xb7: case 0xb8: case 0xb9: case 0xba: {
            uint16_t idx = vm_u2(code + pc + 1u);
            int ps = 0, rs = 0;
            if (!bc_desc_slots(bc_cp_desc(cf, idx), &ps, &rs)) return 0;
            pop = ps + (op == 0xb8u || op == 0xbau ? 0 : 1);
            push = rs;
            break;
        }
        case 0xbb: push = 1; break;
        case 0xbc: case 0xbd: pop = 1; push = 1; break;
        case 0xbe: pop = 1; push = 1; break;
        case 0xbf: pop = 1; break;
        case 0xc0: case 0xc1: pop = 1; push = 1; break;
        case 0xc2: case 0xc3: pop = 1; break;
        case 0xc4: {
            uint8_t wop = code[pc + 1u];
            if (wop == 0x15u || wop == 0x17u || wop == 0x19u) push = 1;
            else if (wop == 0x16u || wop == 0x18u) push = 2;
            else if (wop == 0x36u || wop == 0x38u || wop == 0x3au) pop = 1;
            else if (wop == 0x37u || wop == 0x39u) pop = 2;
            else if (wop == 0x84u) { /* iinc */ }
            else return 0;
            break;
        }
        case 0xc5: {
            if (pc + 4u > len) return 0;
            int dims = (int)code[pc + 3u];
            if (dims <= 0) return 0;
            pop = dims; push = 1;
            break;
        }
        default: return 0;
    }
    *out_pop = pop;
    *out_push = push;
    return 1;
}

static int16_t *bc_depth_analyze(const MethodInfo *m, const ClassFile *cf,
                                 const uint8_t *code, uint32_t len,
                                 const uint8_t *valid_pc) {
    if (!m || !code || len == 0 || len > 65535u) return NULL;
    int16_t *dep = (int16_t *)malloc((size_t)len * sizeof(int16_t));
    uint32_t *q = (uint32_t *)malloc((size_t)len * sizeof(uint32_t));
    if (!dep || !q) { free(dep); free(q); return NULL; }
    for (uint32_t i = 0; i < len; i++) dep[i] = -1;
    int qh = 0, qt = 0;
    int bad = 0;

#define BC_ADD(t_, d_) do { \
        uint32_t _t = (uint32_t)(t_); \
        if (_t >= len || !valid_pc[_t]) { bad = 1; break; } \
        if (dep[_t] < 0) { dep[_t] = (int16_t)(d_); q[qt++] = _t; } \
        else if (dep[_t] != (int16_t)(d_)) { bad = 1; break; } \
    } while (0)

    dep[0] = 0;
    q[qt++] = 0;
    for (uint16_t ei = 0; ei < m->exception_count; ei++) {
        uint32_t hp = m->exceptions[ei].handler_pc;
        if (hp >= len || !valid_pc[hp]) { bad = 1; break; }
        if (dep[hp] < 0) { dep[hp] = 1; q[qt++] = hp; }
        else if (dep[hp] != 1) { bad = 1; break; }
    }
    while (!bad && qh < qt) {
        uint32_t pc = q[qh++];
        uint32_t ilen = bc_insn_len(code, len, pc);
        if (!ilen) { bad = 1; break; }
        uint8_t op = code[pc];
        int pop = 0, push = 0;
        if (!bc_stack_fx(cf, code, len, pc, op, &pop, &push)) { bad = 1; break; }
        int d = (int)dep[pc];
        if (d < pop) { bad = 1; break; }
        int nd = d - pop + push;
        if (nd < 0 || (m->max_stack > 0 && nd > (int)m->max_stack)) { bad = 1; break; }
        int32_t tgt = 0;
        if (op == 0xa7u || op == 0xc8u) {
            tgt = (op == 0xa7u) ? (int32_t)pc + (int16_t)vm_u2(code + pc + 1u)
                                : (int32_t)pc + (int32_t)vm_u4(code + pc + 1u);
            BC_ADD(tgt, nd);
        } else if ((op >= 0x99u && op <= 0xa6u) || op == 0xc6u || op == 0xc7u) {
            tgt = (int32_t)pc + (int16_t)vm_u2(code + pc + 1u);
            BC_ADD(tgt, nd);
            if (pc + ilen < len) BC_ADD(pc + ilen, nd);
            else bad = 1;
        } else if (op == 0xaau) { /* tableswitch */
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            if (pc + 1u + pad + 12u > len) { bad = 1; break; }
            const uint8_t *base = code + pc + 1u + pad;
            int32_t dflt = (int32_t)vm_u4(base);
            int32_t low = (int32_t)vm_u4(base + 4u);
            int32_t high = (int32_t)vm_u4(base + 8u);
            BC_ADD((int32_t)pc + dflt, nd);
            for (int64_t k = 0; k <= (int64_t)high - (int64_t)low; k++) {
                int32_t off = (int32_t)vm_u4(base + 12u + (uint32_t)k * 4u);
                BC_ADD((int32_t)pc + off, nd);
            }
        } else if (op == 0xabu) { /* lookupswitch */
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            if (pc + 1u + pad + 8u > len) { bad = 1; break; }
            const uint8_t *base = code + pc + 1u + pad;
            int32_t dflt = (int32_t)vm_u4(base);
            int32_t npairs = (int32_t)vm_u4(base + 4u);
            BC_ADD((int32_t)pc + dflt, nd);
            for (int64_t k = 0; k < (int64_t)npairs; k++) {
                int32_t off = (int32_t)vm_u4(base + 8u + (uint32_t)k * 8u + 4u);
                BC_ADD((int32_t)pc + off, nd);
            }
        } else if ((op >= 0xacu && op <= 0xb1u) || op == 0xbfu) {
            /* return / athrow：无后继 */
        } else {
            if (pc + ilen <= len) BC_ADD(pc + ilen, nd);
            else bad = 1;
        }
        if (bad) break;
    }
#undef BC_ADD
    free(q);
    if (bad) { free(dep); return NULL; }
    return dep;
}

/* 基本块起点位图：方法入口、跳转目标、分支/返回/athrow 之后、switch 的每个目标 */
static void bc_mark_blocks(const uint8_t *code, uint32_t bc_len, uint8_t *bstart,
                           uint8_t *hard) {
    bstart[0] = 1;
    if (hard) hard[0] = 1;
    int after_term = 0;
    for (uint32_t pc = 0; pc < bc_len; ) {
        uint32_t ilen = bc_insn_len(code, bc_len, pc);
        if (!ilen) return;
        if (after_term) bstart[pc] = 1;
        after_term = 0;
        uint8_t op = code[pc];
        int32_t tgt = 0;
        if (op == 0xaa) { /* tableswitch */
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            const uint8_t *base = code + pc + 1u + pad;
            int32_t dflt = (int32_t)vm_u4(base);
            int32_t low = (int32_t)vm_u4(base + 4u);
            int32_t high = (int32_t)vm_u4(base + 8u);
            if (dflt >= 0 && (uint32_t)(pc + (uint32_t)dflt) < bc_len) {
                bstart[pc + (uint32_t)dflt] = 1;
                if (hard) hard[pc + (uint32_t)dflt] = 1;
            }
            for (int64_t k = 0; k <= (int64_t)high - (int64_t)low; k++) {
                int32_t off = (int32_t)vm_u4(base + 12u + (uint32_t)k * 4u);
                if ((uint32_t)(pc + (uint32_t)off) < bc_len) {
                    bstart[pc + (uint32_t)off] = 1;
                    if (hard) hard[pc + (uint32_t)off] = 1;
                }
            }
            after_term = 1;
        } else if (op == 0xab) { /* lookupswitch */
            uint32_t pad = (4u - ((pc + 1u) % 4u)) % 4u;
            const uint8_t *base = code + pc + 1u + pad;
            int32_t dflt = (int32_t)vm_u4(base);
            int32_t npairs = (int32_t)vm_u4(base + 4u);
            if (dflt >= 0 && (uint32_t)(pc + (uint32_t)dflt) < bc_len) {
                bstart[pc + (uint32_t)dflt] = 1;
                if (hard) hard[pc + (uint32_t)dflt] = 1;
            }
            for (int64_t k = 0; k < (int64_t)npairs; k++) {
                int32_t off = (int32_t)vm_u4(base + 8u + (uint32_t)k * 8u + 4u);
                if ((uint32_t)(pc + (uint32_t)off) < bc_len) {
                    bstart[pc + (uint32_t)off] = 1;
                    if (hard) hard[pc + (uint32_t)off] = 1;
                }
            }
            after_term = 1;
        } else if (op == 0xa7 || op == 0xa8 || (op >= 0x99 && op <= 0xa6) ||
                   op == 0xc6 || op == 0xc7) {
            int32_t off = (int16_t)vm_u2(code + pc + 1u);
            tgt = (int32_t)pc + off;
            if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                bstart[tgt] = 1;
                if (hard) hard[tgt] = 1;
            }
            after_term = 1;
        } else if (op == 0xc8 || op == 0xc9) {
            tgt = (int32_t)pc + (int32_t)vm_u4(code + pc + 1u);
            if (tgt >= 0 && (uint32_t)tgt < bc_len) {
                bstart[tgt] = 1;
                if (hard) hard[tgt] = 1;
            }
            after_term = 1;
        } else if ((op >= 0xac && op <= 0xb1) || op == 0xbf) {
            after_term = 1; /* return / athrow */
        }
        pc += ilen;
    }
}

/* new/newarray 共享：在连续对象堆内做一次线性 bump 分配并清零 Obj。
   成功时 R10 = Obj*，R11 仍为调用者保留值；堆空间未提交/越界时跳 slow。 */
static void emit_inline_bump_obj(X64Buf *b, int kind, CsitSlowJmps *slow) {
    emit_load32(b, R_R8, R_RBX, OFF_VM_HEAP_USED);   /* r8 = 新对象下标（即 handle） */
    emit_mov_rr32(b, R_RDX, R_R8);
    emit_add_imm(b, 0, R_RDX, 1);
    emit_cmp_mem_r32(b, R_RDX, R_RBX, OFF_VM_HEAP_COMMITTED);
    slow_jcc(b, slow, CC_A);                         /* 超出已提交对象容量：慢路径提交/扩容 */
    emit_store32(b, R_RBX, OFF_VM_HEAP_USED, R_RDX);
    emit_add_mem_imm32(b, R_RBX, OFF_VM_HEAP_COUNT, 1);
    emit_load64(b, R_R10, R_RBX, OFF_VM_HEAP_BASE);
    emit_mov_ri32(b, R_RCX, (int32_t)sizeof(Obj));
    emit_imul_rr(b, 1, R_R8, R_RCX);
    emit_alu_rr(b, 1, 0x03u, R_R10, R_R8);           /* r10 = heap_base + index*sizeof(Obj) */
    emit_mov_ri32(b, R_RAX, 0);
    for (int off = 0; off + 8 <= (int)sizeof(Obj); off += 8)
        emit_store64(b, R_R10, off, R_RAX);
    emit_store_u8_imm(b, R_R10, OFF_OBJ_KIND, kind);
}

static void emit_inline_new_site(X64Buf *b, CpClassRes *cr, uint32_t pc) {
    CsitSlowJmps slow;
    slow.n = 0;
    emit_mov_ri64(b, R_R9, (uint64_t)(uintptr_t)cr);
    emit_load64(b, R_R9, R_R9, OFF_CR_LC);
    emit_test_rr(b, 1, R_R9, R_R9);
    slow_jcc(b, &slow, CC_E);
    emit_cmp_mem_u8(b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
    slow_jcc(b, &slow, CC_NE);
    emit_cmp_mem_u8(b, R_R9, OFF_LC_INST_SLOT_READY, 0);
    slow_jcc(b, &slow, CC_E);
    emit_check_push1(b, pc);
    emit_inline_bump_obj(b, OBJ_INSTANCE, &slow);
    emit_store64(b, R_R10, OFF_OBJ_INST_CLASS, R_R9);

    emit_load32(b, R_R11, R_R9, OFF_LC_INST_SLOT_COUNT);
    emit_store32(b, R_R10, OFF_OBJ_SLOT_COUNT, R_R11);
    emit_test_rr(b, 0, R_R11, R_R11);
    uint32_t jz_no_slots = emit_jcc_placeholder(b, CC_E);

    /* <=4 槽：直接指向 Obj 内嵌槽数组（与对象头同一次分配）；否则 arena 分配 */
    emit_cmp_r_imm(b, 0, R_R11, 4);
    uint32_t j_arena = emit_jcc_placeholder(b, CC_A);
    emit_lea64_disp(b, R_R8, R_R10, OFF_OBJ_INLINE_SLOTS);
    emit_store64(b, R_R10, OFF_OBJ_SLOTS, R_R8);
    uint32_t j_copy_ready = emit_jmp_placeholder(b);
    uint32_t arena_off = b->len;
    patch_i32(b, j_arena, (int32_t)((int64_t)arena_off - ((int64_t)j_arena + 4)));
    emit_load64(b, R_RAX, R_RBX, OFF_VM_ARENA_HEAD);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &slow, CC_E);
    emit_load64(b, R_R8, R_RAX, OFF_ARENA_USED);
    emit_load64(b, R_RDX, R_RAX, OFF_ARENA_CAP);
    emit_mov_rr64(b, R_RCX, R_R11);
    emit_shl_imm(b, 1, R_RCX, 3);           /* n * sizeof(uint64_t)=8 */
    emit_alu_rr(b, 1, 0x03u, R_R8, R_RCX);  /* new_used */
    emit_alu_rr(b, 1, 0x3Bu, R_R8, R_RDX);
    slow_jcc(b, &slow, CC_A);               /* 当前 arena 块不够：慢路径换块 */
    emit_store64(b, R_RAX, OFF_ARENA_USED, R_R8);
    emit_alu_rr(b, 1, 0x2Bu, R_R8, R_RCX);  /* old_used */
    emit_alu_rr(b, 1, 0x03u, R_R8, R_RAX);  /* chunk + old_used */
    emit_add_imm(b, 1, R_R8, OFF_ARENA_DATA);
    emit_store64(b, R_R10, OFF_OBJ_SLOTS, R_R8);
    uint32_t copy_ready = b->len;
    patch_i32(b, j_copy_ready, (int32_t)((int64_t)copy_ready - ((int64_t)j_copy_ready + 4)));
    emit_load64(b, R_R9, R_R9, OFF_LC_INST_SLOT_PROTO);
    uint32_t copy_loop = b->len;
    emit_load64(b, R_RDX, R_R9, 0);
    emit_store64(b, R_R8, 0, R_RDX);
    emit_add_imm(b, 1, R_R9, 8);
    emit_add_imm(b, 1, R_R8, 8);
    emit_sub_imm(b, 1, R_R11, 1);
    uint32_t jne_copy = emit_jcc_placeholder(b, CC_NE);
    patch_i32(b, jne_copy, (int32_t)((int64_t)copy_loop - ((int64_t)jne_copy + 4)));

    uint32_t no_slots_off = b->len;
    patch_i32(b, jz_no_slots, (int32_t)((int64_t)no_slots_off - ((int64_t)jz_no_slots + 4)));

    /* 压入引用结果（handle = heap_used - 1） */
    emit_load32(b, R_RAX, R_RBX, OFF_VM_HEAP_USED);
    emit_sub_imm(b, 0, R_RAX, 1);
    emit_stack_slot_addr(b, R_R8, 0);
    emit_store_u8_imm(b, R_R8, 0, VAL_REF);
    emit_store32(b, R_R8, 8, R_RAX);
    emit_add_imm(b, 0, R_R15, 1);
    uint32_t fast_done = emit_jmp_placeholder(b);

    uint32_t slow_off = b->len;
    for (int si = 0; si < slow.n; si++)
        patch_i32(b, slow.off[si], (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
    emit_call_stay_helper(b, (const void *)csit_rt_new, 1, (uint64_t)(uintptr_t)cr,
                          1, (uint64_t)pc << 16);
    uint32_t done_off = b->len;
    patch_i32(b, fast_done, (int32_t)((int64_t)done_off - ((int64_t)fast_done + 4)));
}

static void emit_inline_newarray_site(X64Buf *b, uint8_t atype, uint32_t pc) {
    int kind = -1, shift = 0;
    switch (atype) {
        /* VM 内所有 32 位及更窄的原始数组都按 int32_t 槽（4 字节）存储 */
        case 4u: case 8u: kind = OBJ_BYTE_ARRAY; shift = 2; break;
        case 5u: case 9u: kind = atype == 5u ? OBJ_CHAR_ARRAY : OBJ_SHORT_ARRAY; shift = 2; break;
        case 6u: kind = OBJ_FLOAT_ARRAY; shift = 2; break;
        case 10u: kind = OBJ_INT_ARRAY; shift = 2; break;
        case 7u: kind = OBJ_DOUBLE_ARRAY; shift = 3; break;
        case 11u: kind = OBJ_LONG_ARRAY; shift = 3; break;
        default: break;
    }
    if (kind < 0) {
        emit_call_stay_helper(b, (const void *)csit_rt_newarray, 1, (uint64_t)atype, 1, (uint64_t)pc);
        return;
    }
    CsitSlowJmps slow;
    slow.n = 0;
    emit_check_pop(b, 1, pc);
    emit_stack_slot_addr(b, R_R8, -1);
    emit_cmp_mem_u8(b, R_R8, 0, VAL_INT);
    slow_jcc(b, &slow, CC_NE);
    emit_load32(b, R_R11, R_R8, 8);          /* len */
    emit_test_rr(b, 0, R_R11, R_R11);
    slow_jcc(b, &slow, CC_S);                /* 负数/非法长度交慢路径报错 */
    emit_inline_bump_obj(b, kind, &slow);
    emit_store32(b, R_R10, OFF_OBJ_LENGTH, R_R11);
    emit_store_u8_imm(b, R_R10, OFF_OBJ_TEXT_OWNED, OBJ_FLAG_DATA_ARENA);

    /* 元素缓冲：count=(len>0?len:1)，bytes 向上取整到 8 字节后从 arena bump，并清零 */
    emit_mov_rr32(b, R_RCX, R_R11);
    emit_test_rr(b, 0, R_RCX, R_RCX);
    uint32_t nz_len = emit_jcc_placeholder(b, CC_NE);
    emit_mov_ri32(b, R_RCX, 1);
    bind_here(b, nz_len);
    if (shift) emit_shl_imm(b, 1, R_RCX, (uint8_t)shift);
    emit_add_imm(b, 1, R_RCX, 7);
    emit_shr_imm32(b, R_RCX, 3);
    emit_shl_imm(b, 1, R_RCX, 3);            /* aligned bytes */

    emit_load64(b, R_RAX, R_RBX, OFF_VM_ARENA_HEAD);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    slow_jcc(b, &slow, CC_E);
    emit_load64(b, R_R8, R_RAX, OFF_ARENA_USED);
    emit_load64(b, R_RDX, R_RAX, OFF_ARENA_CAP);
    emit_mov_rr64(b, R_R9, R_R8);
    emit_alu_rr(b, 1, 0x03u, R_R9, R_RCX);  /* new_used */
    emit_alu_rr(b, 1, 0x3Bu, R_R9, R_RDX);
    slow_jcc(b, &slow, CC_A);
    emit_store64(b, R_RAX, OFF_ARENA_USED, R_R9);
    emit_alu_rr(b, 1, 0x03u, R_R8, R_RAX);
    emit_add_imm(b, 1, R_R8, OFF_ARENA_DATA); /* r8 = buf */
    emit_store64(b, R_R10, OFF_OBJ_INTS, R_R8);
    emit_mov_rr64(b, R_R9, R_R8);             /* zero cursor */
    emit_shr_imm32(b, R_RCX, 3);              /* qword 数（r32 足够，len 为 int） */
    emit_test_rr(b, 0, R_RCX, R_RCX);
    uint32_t z_done = emit_jcc_placeholder(b, CC_E);
    emit_mov_ri32(b, R_RAX, 0);
    uint32_t zero_loop = b->len;
    emit_store64(b, R_R9, 0, R_RAX);
    emit_add_imm(b, 1, R_R9, 8);
    emit_sub_imm(b, 1, R_RCX, 1);
    uint32_t jne_z = emit_jcc_placeholder(b, CC_NE);
    patch_i32(b, jne_z, (int32_t)((int64_t)zero_loop - ((int64_t)jne_z + 4)));
    bind_here(b, z_done);

    emit_load32(b, R_RAX, R_RBX, OFF_VM_HEAP_USED);
    emit_sub_imm(b, 0, R_RAX, 1);
    emit_stack_slot_addr(b, R_R8, -1);
    emit_store_u8_imm(b, R_R8, 0, VAL_REF);
    emit_store32(b, R_R8, 8, R_RAX);
    uint32_t fast_done = emit_jmp_placeholder(b);

    uint32_t slow_off = b->len;
    for (int si = 0; si < slow.n; si++)
        patch_i32(b, slow.off[si], (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
    emit_call_stay_helper(b, (const void *)csit_rt_newarray, 1, (uint64_t)atype, 1, (uint64_t)pc);
    uint32_t done_off = b->len;
    patch_i32(b, fast_done, (int32_t)((int64_t)done_off - ((int64_t)fast_done + 4)));
}

typedef struct {
    uint32_t table_off;
    uint32_t slot_base;
    uint32_t stride;
    uint32_t count;
    uint32_t *target_pcs;
} CsitSwitchTab;

static int csit_switch_tab_add(CsitSwitchTab **arr, int *n, int *cap,
                               uint32_t table_off, uint32_t slot_base,
                               uint32_t stride, uint32_t count,
                               uint32_t *targets) {
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 4;
        CsitSwitchTab *tmp = (CsitSwitchTab *)realloc(*arr, (size_t)nc * sizeof(*tmp));
        if (!tmp) return -1;
        *arr = tmp; *cap = nc;
    }
    (*arr)[*n].table_off = table_off;
    (*arr)[*n].slot_base = slot_base;
    (*arr)[*n].stride = stride;
    (*arr)[*n].count = count;
    (*arr)[*n].target_pcs = targets;
    (*n)++;
    return 0;
}

static void csit_switch_tab_free(CsitSwitchTab *tabs, int ntabs) {
    for (int i = 0; i < ntabs; i++) free(tabs[i].target_pcs);
    free(tabs);
}

static int csit_compile_method_impl(Vm *vm, LoadedClass *owner, MethodInfo *m) {
    if (!owner || !m) return -1;
    if (m->csit_state != 0) return (m->csit_state == 1) ? 0 : -1;
    if ((m->access_flags & (ACC_NATIVE | ACC_ABSTRACT)) || !m->code ||
        m->code_len == 0 || m->code_len > 16384u) {
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }

    const uint8_t *code = m->code;
    uint32_t bc_len = m->code_len;
    ClassFile *cf = &owner->cf;
    CsitSwitchTab *swtabs = NULL;
    int nswtabs = 0, swtabs_cap = 0;

    /* 预扩容常量池解析缓存，确保其内部数组指针在该类后续生命周期内固定不变 */
    if (cf->cp_count > 0 && !cp_res_ensure(owner, cf->cp_count)) {
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }

    /* 第一遍扫描：标记所有合法字节码指令起点 */
    uint8_t *valid_pc = (uint8_t *)calloc(bc_len, 1);
    if (!valid_pc) {
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }
    for (uint32_t pc = 0; pc < bc_len; ) {
        uint32_t ilen = bc_insn_len(code, bc_len, pc);
        if (ilen == 0) {
            /* 含非法截断指令（如负面测试坏 class）：跳过整方法交给解释器报错 */
            free(valid_pc);
            m->csit_state = -1;
            csit_stat_skipped();
            return -1;
        }
        valid_pc[pc] = 1;
        pc += ilen;
    }
    VmTypeMap tmap;
    memset(&tmap, 0, sizeof(tmap));
    int16_t *sdepth = NULL;
    if (!getenv("CSG_CSIT_NO_SDEPTH")) {
        if (!getenv("CSG_CSIT_NO_VERIFY") && vm_verify_collect(owner, m, &tmap)) {
            sdepth = tmap.sdepth;
            tmap.sdepth = NULL; /* 所有权转交给 sdepth，沿用底部统一 free(sdepth) */
        } else {
            sdepth = bc_depth_analyze(m, cf, code, bc_len, valid_pc);
        }
    }

    CsitMethod *cm = (CsitMethod *)calloc(1, sizeof(CsitMethod) + bc_len * sizeof(uint32_t));
    if (!cm) {
        free(valid_pc);
        free(sdepth);
        vm_typemap_free(&tmap);
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }
    cm->bc_len = bc_len;

    /* 基本块起点位图（融合编译只允许在块首尝试，且不跨越内部块起点） */
    uint8_t *bstart = NULL;
    uint8_t *bhard = NULL;
    if (csit_block_enabled()) {
        bstart = (uint8_t *)calloc(bc_len, 1);
        bhard = (uint8_t *)calloc(bc_len, 1);
        if (bstart && bhard) bc_mark_blocks(code, bc_len, bstart, bhard);
    }

    X64Buf b;
    x64_init(&b, bc_len * 20u + 256u);
    b.sdepth = sdepth;
    b.sdepth_len = sdepth ? bc_len : 0;
    b.smax = (int32_t)m->max_stack;
    b.ltypes = tmap.ltypes;
    b.stypes = tmap.stypes;
    b.vmax_locals = tmap.max_locals;
    b.vmax_stack = tmap.max_stack;
    b.last_slot_reg = -1;
    b.last_stack_slot = -1;
    uint32_t method_expand = 0; /* 本方法已接受的调用点直呼展开字节数 */

    /* ===== 发射统一序言（Prologue） =====
     * 入参：rcx=vm, rdx=f, r8=resume_rip, r9d=preempt_on */
    emit_push(&b, R_RBP);
    emit_push(&b, R_RBX);
    emit_push(&b, R_RSI);
    emit_push(&b, R_RDI);
    emit_push(&b, R_R12);
    emit_push(&b, R_R13);
    emit_push(&b, R_R14);
    emit_push(&b, R_R15);
    emit_sub_imm(&b, 1, R_RSP, 40); /* 7*8 + 40 = 96 (16B 对齐 + 32B MS shadow space) */

    emit_mov_rr64(&b, R_RBX, R_RCX);                  /* rbx = vm */
    emit_mov_rr64(&b, R_RBP, R_R9);                   /* rbp = preempt_on（供直呼序列透传） */
    emit_mov_rr64(&b, R_R12, R_RDX);                  /* r12 = f */
    emit_load64(&b, R_R13, R_R12, OFF_FRAME_LOCALS);  /* r13 = f->locals */
    emit_load64(&b, R_R14, R_R12, OFF_FRAME_STACK);   /* r14 = f->stack */
    emit_load32_sxd(&b, R_R15, R_R12, OFF_FRAME_SP);  /* r15 = f->sp */
    emit_load32(&b, R_RDI, R_R12, OFF_FRAME_STACK_CAP); /* edi = f->stack_cap */

    emit_mov_ri32(&b, R_RSI, 0x40000000);
    emit_test_rr(&b, 0, R_R9, R_R9);
    uint32_t no_preempt = emit_jcc_placeholder(&b, CC_E);
    emit_mov_ri32(&b, R_RSI, 1024);
    bind_here(&b, no_preempt);

    emit_test_rr(&b, 1, R_R8, R_R8);
    uint32_t go_pc0 = emit_jcc_placeholder(&b, CC_E);
    emit_jmp_reg(&b, R_R8);
    bind_here(&b, go_pc0);

    /* ===== 第二遍扫描：逐条字节码生成原生 x86_64 指令 ===== */
    for (uint32_t pc = 0; pc < bc_len; ) {
        uint32_t ilen = bc_insn_len(code, bc_len, pc);
        cm->entry_off[pc] = b.len;
        uint8_t op = code[pc];
        b.cur_pc = pc;
        b.last_slot_reg = -1;
        b.last_stack_slot = -1;

        /* 先尝试把这个基本块整段融合成寄存器版机器码；不成立就逐条发射 */
        if (bstart && bstart[pc]) {
            uint32_t bend = 0;
            if (emit_block_super(&b, m, cf, code, bc_len, pc, bstart, bhard, &bend)) {
                pc = bend;
                continue;
            }
        }

        switch (op) {
            case 0x00: /* nop */
                break;

            case 0x01: /* aconst_null */
                emit_push_const1(&b, VAL_NULL, 0, pc);
                break;

            case 0x02: case 0x03: case 0x04: case 0x05:
            case 0x06: case 0x07: case 0x08: /* iconst_m1 .. iconst_5 */
                emit_push_const1(&b, VAL_INT, (int32_t)op - 3, pc);
                break;

            case 0x09: case 0x0a: /* lconst_0, lconst_1 */
                emit_push_const2(&b, VAL_LONG, (uint64_t)(op - 0x09u), pc);
                break;

            case 0x0b: case 0x0c: case 0x0d: { /* fconst_0 .. fconst_2 */
                float fv = (float)(op - 0x0bu);
                uint32_t bits = 0;
                memcpy(&bits, &fv, 4);
                emit_push_const1(&b, VAL_FLOAT, (int32_t)bits, pc);
                break;
            }
            case 0x0e: case 0x0f: { /* dconst_0, dconst_1 */
                double dv = (double)(op - 0x0eu);
                uint64_t bits = 0;
                memcpy(&bits, &dv, 8);
                emit_push_const2(&b, VAL_DOUBLE, bits, pc);
                break;
            }
            case 0x10: /* bipush */
                emit_push_const1(&b, VAL_INT, (int32_t)(int8_t)code[pc + 1u], pc);
                break;

            case 0x11: /* sipush */
                emit_push_const1(&b, VAL_INT, (int32_t)(int16_t)vm_u2(code + pc + 1u), pc);
                break;

            case 0x12: case 0x13: { /* ldc / ldc_w */
                uint16_t idx = (op == 0x12u) ? (uint16_t)code[pc + 1u] : vm_u2(code + pc + 1u);
                if (idx == 0 || idx >= cf->cp_count) {
                    emit_deopt_at(&b, pc);
                    break;
                }
                CpEntry *e = &cf->cp[idx];
                if (e->tag == 3u) {
                    int32_t iv = (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo);
                    emit_push_const1(&b, VAL_INT, iv, pc);
                } else if (e->tag == 4u) {
                    uint32_t bits = ((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo;
                    emit_push_const1(&b, VAL_FLOAT, (int32_t)bits, pc);
                } else if (e->tag == 7u || e->tag == 8u || e->tag == 16u) {
                    CpClassRes *cr = cp_class_slot(owner, idx);
                    if (cr && cr->ldc_ready) {
                        emit_push_const1(&b, VAL_REF, cr->ldc_handle, pc);
                    } else if (cr) {
                        emit_check_push1(&b, pc);
                        emit_mov_ri64(&b, R_RCX, (uint64_t)(uintptr_t)cr);
                        emit_cmp_mem_u8(&b, R_RCX, OFF_CR_LDC_READY, 0);
                        emit_jcc_deopt(&b, CC_E, pc);
                        emit_load32(&b, R_RDX, R_RCX, OFF_CR_LDC_HANDLE);
                        emit_stack_slot_addr(&b, R_RAX, 0);
                        emit_store_u8_imm(&b, R_RAX, 0, VAL_REF);
                        emit_store32(&b, R_RAX, 8, R_RDX);
                        emit_add_imm(&b, 0, R_R15, 1);
                    } else {
                        emit_deopt_at(&b, pc);
                    }
                } else {
                    emit_deopt_at(&b, pc);
                }
                break;
            }
            case 0x14: { /* ldc2_w */
                uint16_t idx = vm_u2(code + pc + 1u);
                if (idx == 0 || idx >= cf->cp_count) { emit_deopt_at(&b, pc); break; }
                CpEntry *e = &cf->cp[idx];
                uint64_t bits = ((uint64_t)e->u.lval.hi << 32) | (uint64_t)e->u.lval.lo;
                if (e->tag == 5u) emit_push_const2(&b, VAL_LONG, bits, pc);
                else if (e->tag == 6u) emit_push_const2(&b, VAL_DOUBLE, bits, pc);
                else emit_deopt_at(&b, pc);
                break;
            }
            case 0x15: case 0x19: /* iload / aload */
            case 0x1a: case 0x1b: case 0x1c: case 0x1d:
            case 0x2a: case 0x2b: case 0x2c: case 0x2d: {
                uint16_t slot = (op == 0x15u || op == 0x19u) ? (uint16_t)code[pc + 1u]
                              : (op <= 0x1du ? (uint16_t)(op - 0x1au) : (uint16_t)(op - 0x2au));
                if (slot >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_push1(&b, pc);
                emit_load_v128(&b, 0, R_R13, (int32_t)slot * 16);
                emit_stack_slot_addr(&b, R_RAX, 0);
                emit_store_v128(&b, R_RAX, 0, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x17: case 0x22: case 0x23: case 0x24: case 0x25: { /* fload */
                uint16_t slot = (op == 0x17u) ? (uint16_t)code[pc + 1u] : (uint16_t)(op - 0x22u);
                if (slot >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_push1(&b, pc);
                emit_expect_kind(&b, R_R13, (int32_t)slot * 16, VAL_FLOAT, pc);
                emit_load_v128(&b, 0, R_R13, (int32_t)slot * 16);
                emit_stack_slot_addr(&b, R_RAX, 0);
                emit_store_v128(&b, R_RAX, 0, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x16: case 0x1e: case 0x1f: case 0x20: case 0x21: /* lload */
            case 0x18: case 0x26: case 0x27: case 0x28: case 0x29: { /* dload */
                int is_dbl = (op == 0x18u || (op >= 0x26u && op <= 0x29u));
                uint16_t slot = (op == 0x16u || op == 0x18u) ? (uint16_t)code[pc + 1u]
                              : (is_dbl ? (uint16_t)(op - 0x26u) : (uint16_t)(op - 0x1eu));
                uint8_t want_k = is_dbl ? VAL_DOUBLE : VAL_LONG;
                if (slot + 1u >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_push2(&b, pc);
                emit_expect_kind(&b, R_R13, (int32_t)slot * 16, want_k, pc);
                emit_load64(&b, R_RDX, R_R13, (int32_t)slot * 16 + 8);
                emit_stack_slot_addr(&b, R_RAX, 0);
                emit_store_u8_imm(&b, R_RAX, 0, want_k);
                emit_store64(&b, R_RAX, 8, R_RDX);
                emit_store_u8_imm(&b, R_RAX, 16, VAL_TOP);
                emit_store32_imm(&b, R_RAX, 24, 0);
                emit_add_imm(&b, 0, R_R15, 2);
                break;
            }
            case 0x36: case 0x3a: /* istore / astore */
            case 0x3b: case 0x3c: case 0x3d: case 0x3e:
            case 0x4b: case 0x4c: case 0x4d: case 0x4e: {
                uint16_t slot = (op == 0x36u || op == 0x3au) ? (uint16_t)code[pc + 1u]
                              : (op <= 0x3eu ? (uint16_t)(op - 0x3bu) : (uint16_t)(op - 0x4bu));
                if (slot >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_RAX, -1);
                emit_sub_imm(&b, 0, R_R15, 1);
                emit_load_v128(&b, 0, R_RAX, 0);
                emit_store_v128(&b, R_R13, (int32_t)slot * 16, 0);
                break;
            }
            case 0x38: case 0x43: case 0x44: case 0x45: case 0x46: { /* fstore */
                uint16_t slot = (op == 0x38u) ? (uint16_t)code[pc + 1u] : (uint16_t)(op - 0x43u);
                if (slot >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_RAX, -1);
                emit_expect_kind(&b, R_RAX, 0, VAL_FLOAT, pc);
                emit_load_v128(&b, 0, R_RAX, 0);
                emit_store_v128(&b, R_R13, (int32_t)slot * 16, 0);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x37: case 0x3f: case 0x40: case 0x41: case 0x42: /* lstore */
            case 0x39: case 0x47: case 0x48: case 0x49: case 0x4a: { /* dstore */
                int is_dbl = (op == 0x39u || (op >= 0x47u && op <= 0x4au));
                uint16_t slot = (op == 0x37u || op == 0x39u) ? (uint16_t)code[pc + 1u]
                              : (is_dbl ? (uint16_t)(op - 0x47u) : (uint16_t)(op - 0x3fu));
                uint8_t want_k = is_dbl ? VAL_DOUBLE : VAL_LONG;
                if (slot + 1u >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_RAX, -2);
                emit_expect_kind(&b, R_RAX, 16, VAL_TOP, pc);
                emit_expect_kind(&b, R_RAX, 0, want_k, pc);
                emit_load64(&b, R_RDX, R_RAX, 8);
                emit_store_u8_imm(&b, R_R13, (int32_t)slot * 16, want_k);
                emit_store64(&b, R_R13, (int32_t)slot * 16 + 8, R_RDX);
                emit_store_u8_imm(&b, R_R13, (int32_t)(slot + 1u) * 16, VAL_TOP);
                emit_store32_imm(&b, R_R13, (int32_t)(slot + 1u) * 16 + 8, 0);
                emit_sub_imm(&b, 0, R_R15, 2);
                break;
            }
            /* ===== 数组加载 ===== */
            case 0x2e: case 0x2f: case 0x30: case 0x31: case 0x32:
            case 0x33: case 0x34: case 0x35: {
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2); /* r8 = &stack[sp-2] (arr), r8+16 = idx */
                emit_expect_kind(&b, R_R8, 16, VAL_INT, pc);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc); /* VAL_NULL 交给解释器抛 NPE */
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc); /* rax = Obj* */
                emit_load_u8(&b, R_RCX, R_RAX, OFF_OBJ_KIND);
                if (op == 0x32u) {
                    /* aaload: OBJ_STRING_ARRAY 与 OBJ_REF_ARRAY 相邻 */
                    emit_sub_imm(&b, 0, R_RCX, OBJ_STRING_ARRAY);
                    emit_cmp_r_imm(&b, 0, R_RCX, 1);
                    emit_jcc_deopt(&b, CC_A, pc);
                    emit_load64(&b, R_R9, R_RAX, OFF_OBJ_REFS);
                } else {
                    const int want_kind = (op == 0x2fu) ? OBJ_LONG_ARRAY
                                        : (op == 0x30u) ? OBJ_FLOAT_ARRAY
                                        : (op == 0x31u) ? OBJ_DOUBLE_ARRAY
                                        : (op == 0x33u) ? OBJ_BYTE_ARRAY
                                        : (op == 0x34u) ? OBJ_CHAR_ARRAY
                                        : (op == 0x35u) ? OBJ_SHORT_ARRAY
                                        : OBJ_INT_ARRAY;
                    emit_cmp_r_imm(&b, 0, R_RCX, want_kind);
                    emit_jcc_deopt(&b, CC_NE, pc);
                    emit_load64(&b, R_R9, R_RAX, OFF_OBJ_INTS); /* 与 longs/floats/... 同一 union 偏移 */
                }
                emit_test_rr(&b, 1, R_R9, R_R9);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_load32(&b, R_RDX, R_R8, 24); /* index */
                emit_test_rr(&b, 0, R_RDX, R_RDX);
                emit_jcc_deopt(&b, CC_S, pc);
                emit_cmp_mem_r32(&b, R_RDX, R_RAX, OFF_OBJ_LENGTH);
                emit_jcc_deopt(&b, CC_GE, pc);
                switch (op) {
                    case 0x2f: /* laload */
                    case 0x31: /* daload */
                        emit_load64_sib(&b, R_RAX, R_R9, R_RDX, 3);
                        emit_store_u8_imm(&b, R_R8, 0, op == 0x2fu ? VAL_LONG : VAL_DOUBLE);
                        emit_store64(&b, R_R8, 8, R_RAX);
                        emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                        emit_store32_imm(&b, R_R8, 24, 0);
                        /* 净栈深不变（2 槽进 2 槽出） */
                        break;
                    case 0x32: { /* aaload */
                        emit_load32_sib(&b, R_RAX, R_R9, R_RDX, 2);
                        emit_test_rr(&b, 0, R_RAX, R_RAX);
                        uint32_t is_null = emit_jcc_placeholder(&b, CC_S);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_REF);
                        emit_store32(&b, R_R8, 8, R_RAX);
                        uint32_t done_a = emit_jmp_placeholder(&b);
                        bind_here(&b, is_null);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_NULL);
                        emit_store32_imm(&b, R_R8, 8, 0);
                        bind_here(&b, done_a);
                        emit_sub_imm(&b, 0, R_R15, 1);
                        break;
                    }
                    case 0x30: /* faload */
                        emit_load32_sib(&b, R_RAX, R_R9, R_RDX, 2);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_FLOAT);
                        emit_store32(&b, R_R8, 8, R_RAX);
                        emit_sub_imm(&b, 0, R_R15, 1);
                        break;
                    case 0x33: /* baload（有符号字节） */
                        emit_loadsx8_sib(&b, R_RAX, R_R9, R_RDX, 2);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                        emit_store32(&b, R_R8, 8, R_RAX);
                        emit_sub_imm(&b, 0, R_R15, 1);
                        break;
                    case 0x34: /* caload（无符号字符） */
                        emit_loadzx16_sib(&b, R_RAX, R_R9, R_RDX, 2);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                        emit_store32(&b, R_R8, 8, R_RAX);
                        emit_sub_imm(&b, 0, R_R15, 1);
                        break;
                    case 0x35: /* saload（有符号短整） */
                        emit_loadsx16_sib(&b, R_RAX, R_R9, R_RDX, 2);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                        emit_store32(&b, R_R8, 8, R_RAX);
                        emit_sub_imm(&b, 0, R_R15, 1);
                        break;
                    default: /* 0x2e iaload */
                        emit_load32_sib(&b, R_RAX, R_R9, R_RDX, 2);
                        emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                        emit_store32(&b, R_R8, 8, R_RAX);
                        emit_sub_imm(&b, 0, R_R15, 1);
                        break;
                }
                break;
            }

            /* ===== 数组存储 ===== */
            case 0x4f: case 0x50: case 0x51: case 0x52: case 0x54:
            case 0x55: case 0x56: {
                int wide = (op == 0x50u || op == 0x52u);
                int slots = wide ? 4 : 3;
                emit_check_pop(&b, slots, pc);
                emit_stack_slot_addr(&b, R_R8, -slots);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_INT, pc);
                if (wide) {
                    emit_expect_kind(&b, R_R8, 32, op == 0x50u ? VAL_LONG : VAL_DOUBLE, pc);
                    emit_expect_kind(&b, R_R8, 48, VAL_TOP, pc);
                } else if (op == 0x51u) {
                    emit_expect_kind(&b, R_R8, 32, VAL_FLOAT, pc);
                } else {
                    emit_expect_kind(&b, R_R8, 32, VAL_INT, pc);
                }
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc); /* rax = Obj* */
                const int want_kind = (op == 0x50u) ? OBJ_LONG_ARRAY
                                    : (op == 0x51u) ? OBJ_FLOAT_ARRAY
                                    : (op == 0x52u) ? OBJ_DOUBLE_ARRAY
                                    : (op == 0x54u) ? OBJ_BYTE_ARRAY
                                    : (op == 0x55u) ? OBJ_CHAR_ARRAY
                                    : (op == 0x56u) ? OBJ_SHORT_ARRAY
                                    : OBJ_INT_ARRAY;
                emit_load_u8(&b, R_RCX, R_RAX, OFF_OBJ_KIND);
                emit_cmp_r_imm(&b, 0, R_RCX, want_kind);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_load64(&b, R_R9, R_RAX, OFF_OBJ_INTS);
                emit_test_rr(&b, 1, R_R9, R_R9);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_load32(&b, R_RDX, R_R8, 24);
                emit_test_rr(&b, 0, R_RDX, R_RDX);
                emit_jcc_deopt(&b, CC_S, pc);
                emit_cmp_mem_r32(&b, R_RDX, R_RAX, OFF_OBJ_LENGTH);
                emit_jcc_deopt(&b, CC_GE, pc);
                if (wide) {
                    emit_load64(&b, R_RAX, R_R8, 40);
                    emit_store64_sib(&b, R_R9, R_RDX, 3, R_RAX);
                    emit_sub_imm(&b, 0, R_R15, 4);
                } else {
                    emit_load32(&b, R_RAX, R_R8, 40);
                    if (op == 0x54u) emit_ext_eax(&b, 0);      /* int8 */
                    else if (op == 0x55u) emit_ext_eax(&b, 1); /* uint16 */
                    else if (op == 0x56u) emit_ext_eax(&b, 2); /* int16 */
                    emit_store32_sib(&b, R_R9, R_RDX, 2, R_RAX);
                    emit_sub_imm(&b, 0, R_R15, 3);
                }
                break;
            }
            case 0x53: { /* aastore：C 辅助完成类型检查与异常投递 */
                emit_call_stay_helper(&b, (const void *)csit_rt_aastore, 1, (uint64_t)pc, 0, 0);
                break;
            }

            /* ===== 栈操作 ===== */
            case 0x57: /* pop */
                emit_check_pop(&b, 1, pc);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            case 0x58: /* pop2 */
                emit_check_pop(&b, 2, pc);
                emit_sub_imm(&b, 0, R_R15, 2);
                break;
            case 0x59: { /* dup */
                emit_check_pop(&b, 1, pc);
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_stack_slot_addr(&b, R_RAX, 0);
                emit_load_v128(&b, 0, R_R8, 0);
                emit_store_v128(&b, R_RAX, 0, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x5a: { /* dup_x1: [a,b] -> [b,a,b] */
                emit_check_pop(&b, 2, pc);
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_load_v128(&b, 0, R_R8, 16);  /* b */
                emit_load_v128(&b, 1, R_R8, 0);   /* a */
                emit_store_v128(&b, R_R8, 0, 0);  /* slot0 = b */
                emit_store_v128(&b, R_R8, 16, 1); /* slot1 = a */
                emit_store_v128(&b, R_R8, 32, 0); /* slot2 = b */
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x5b: { /* dup_x2: [a,b,c] -> [c,a,b,c] */
                emit_check_pop(&b, 3, pc);
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -3);
                emit_load_v128(&b, 0, R_R8, 32);  /* v1 */
                emit_load_v128(&b, 1, R_R8, 16);  /* v2 */
                emit_store_v128(&b, R_R8, 32, 1);
                emit_store_v128(&b, R_R8, 48, 0);
                emit_load_v128(&b, 1, R_R8, 0);   /* v3 */
                emit_store_v128(&b, R_R8, 16, 1);
                emit_store_v128(&b, R_R8, 0, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x5c: { /* dup2 */
                emit_check_pop(&b, 2, pc);
                emit_check_push2(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_load_v128(&b, 0, R_R8, 0);
                emit_load_v128(&b, 1, R_R8, 16);
                emit_store_v128(&b, R_R8, 32, 0);
                emit_store_v128(&b, R_R8, 48, 1);
                emit_add_imm(&b, 0, R_R15, 2);
                break;
            }
            case 0x5d: { /* dup2_x1: [a,b,c] -> [b,c,a,b,c] */
                emit_check_pop(&b, 3, pc);
                emit_check_push2(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -3);
                emit_load_v128(&b, 0, R_R8, 32); /* v0=c */
                emit_load_v128(&b, 1, R_R8, 16); /* v1=b */
                emit_load_v128(&b, 2, R_R8, 0);  /* v2=a */
                emit_store_v128(&b, R_R8, 48, 1); /* slot3=b */
                emit_store_v128(&b, R_R8, 64, 0); /* slot4=c */
                emit_store_v128(&b, R_R8, 32, 2); /* slot2=a */
                emit_store_v128(&b, R_R8, 0, 1);  /* slot0=b */
                emit_store_v128(&b, R_R8, 16, 0); /* slot1=c */
                emit_add_imm(&b, 0, R_R15, 2);
                break;
            }
            case 0x5e: { /* dup2_x2: [a,b,c,d] -> [c,d,a,b,c,d] */
                emit_check_pop(&b, 4, pc);
                emit_check_push2(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -4);
                emit_load_v128(&b, 0, R_R8, 32); /* c */
                emit_load_v128(&b, 1, R_R8, 48); /* d */
                emit_store_v128(&b, R_R8, 64, 0);
                emit_store_v128(&b, R_R8, 80, 1);
                emit_load_v128(&b, 0, R_R8, 0);  /* a */
                emit_load_v128(&b, 1, R_R8, 16); /* b */
                emit_store_v128(&b, R_R8, 32, 0);
                emit_store_v128(&b, R_R8, 48, 1);
                emit_load_v128(&b, 0, R_R8, 64); /* c */
                emit_load_v128(&b, 1, R_R8, 80); /* d */
                emit_store_v128(&b, R_R8, 0, 0);
                emit_store_v128(&b, R_R8, 16, 1);
                emit_add_imm(&b, 0, R_R15, 2);
                break;
            }
            case 0x5f: { /* swap */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_load_v128(&b, 0, R_R8, 0);
                emit_load_v128(&b, 1, R_R8, 16);
                emit_store_v128(&b, R_R8, 0, 1);
                emit_store_v128(&b, R_R8, 16, 0);
                break;
            }

            /* ===== int 二元运算 ===== */
            case 0x60: case 0x64: case 0x68: case 0x6c: case 0x70:
            case 0x78: case 0x7a: case 0x7c:
            case 0x7e: case 0x80: case 0x82: {
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_INT, pc);
                emit_load32(&b, R_RAX, R_R8, 8);
                emit_load32(&b, R_RCX, R_R8, 24);
                switch (op) {
                    case 0x60: emit_alu_rr(&b, 0, 0x03u, R_RAX, R_RCX); break;
                    case 0x64: emit_alu_rr(&b, 0, 0x2Bu, R_RAX, R_RCX); break;
                    case 0x68: emit_imul_rr(&b, 0, R_RAX, R_RCX); break;
                    case 0x6c: case 0x70: {
                        emit_test_rr(&b, 0, R_RCX, R_RCX);
                        emit_jcc_deopt(&b, CC_E, pc);
                        emit_cmp_r_imm(&b, 0, R_RAX, (int32_t)0x80000000u);
                        uint32_t not_min = emit_jcc_placeholder(&b, CC_NE);
                        emit_cmp_r_imm(&b, 0, R_RCX, -1);
                        emit_jcc_deopt(&b, CC_E, pc); /* INT_MIN / -1：交解释器 */
                        bind_here(&b, not_min);
                        emit_cdq(&b);
                        emit_idiv_r(&b, 0, R_RCX);
                        if (op == 0x70u) emit_mov_rr32(&b, R_RAX, R_RDX);
                        break;
                    }
                    case 0x78: emit_shift_cl(&b, 0, 4, R_RAX); break;
                    case 0x7a: emit_shift_cl(&b, 0, 7, R_RAX); break;
                    case 0x7c: emit_shift_cl(&b, 0, 5, R_RAX); break;
                    case 0x7e: emit_alu_rr(&b, 0, 0x23u, R_RAX, R_RCX); break;
                    case 0x80: emit_alu_rr(&b, 0, 0x0Bu, R_RAX, R_RCX); break;
                    case 0x82: emit_alu_rr(&b, 0, 0x33u, R_RAX, R_RCX); break;
                }
                emit_store32(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            /* ===== long 二元运算 ===== */
            case 0x61: case 0x65: case 0x69: case 0x6d: case 0x71:
            case 0x7f: case 0x81: case 0x83: {
                emit_check_pop(&b, 4, pc);
                emit_stack_slot_addr(&b, R_R8, -4);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_expect_kind(&b, R_R8, 32, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 48, VAL_TOP, pc);
                emit_load64(&b, R_RAX, R_R8, 8);
                emit_load64(&b, R_RCX, R_R8, 40);
                switch (op) {
                    case 0x61: emit_alu_rr(&b, 1, 0x03u, R_RAX, R_RCX); break;
                    case 0x65: emit_alu_rr(&b, 1, 0x2Bu, R_RAX, R_RCX); break;
                    case 0x69: emit_imul_rr(&b, 1, R_RAX, R_RCX); break;
                    case 0x6d: case 0x71: {
                        emit_test_rr(&b, 1, R_RCX, R_RCX);
                        emit_jcc_deopt(&b, CC_E, pc);
                        emit_mov_ri64(&b, R_RDX, 0x8000000000000000ULL);
                        emit_alu_rr(&b, 1, 0x3Bu, R_RAX, R_RDX);
                        uint32_t not_min = emit_jcc_placeholder(&b, CC_NE);
                        emit_cmp_r_imm(&b, 1, R_RCX, -1);
                        emit_jcc_deopt(&b, CC_E, pc); /* LONGMIN / -1：交解释器 */
                        bind_here(&b, not_min);
                        emit_cqo(&b);
                        emit_idiv_r(&b, 1, R_RCX);
                        if (op == 0x71u) emit_mov_rr64(&b, R_RAX, R_RDX);
                        break;
                    }
                    case 0x7f: emit_alu_rr(&b, 1, 0x23u, R_RAX, R_RCX); break;
                    case 0x81: emit_alu_rr(&b, 1, 0x0Bu, R_RAX, R_RCX); break;
                    case 0x83: emit_alu_rr(&b, 1, 0x33u, R_RAX, R_RCX); break;
                }
                emit_store64(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 2);
                break;
            }
            /* ===== long 移位（计数为 int） ===== */
            case 0x79: case 0x7b: case 0x7d: {
                emit_check_pop(&b, 3, pc);
                emit_stack_slot_addr(&b, R_R8, -3);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_expect_kind(&b, R_R8, 32, VAL_INT, pc);
                emit_load64(&b, R_RAX, R_R8, 8);
                emit_load32(&b, R_RCX, R_R8, 40);
                emit_shift_cl(&b, 1, op == 0x79u ? 4 : (op == 0x7bu ? 7 : 5), R_RAX);
                emit_store64(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            /* ===== float / double 二元运算 ===== */
            case 0x62: case 0x66: case 0x6a: case 0x6e: {
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_FLOAT, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_FLOAT, pc);
                emit_sse_mem(&b, 0xF3u, 0, 0x10u, 0, R_R8, 8);
                emit_sse_mem(&b, 0xF3u, 0, 0x10u, 1, R_R8, 24);
                uint8_t sseop = op == 0x62u ? 0x58u : op == 0x66u ? 0x5Cu
                              : op == 0x6au ? 0x59u : 0x5Eu;
                emit_sse_rr(&b, 0xF3u, sseop, 0, 1);
                emit_sse_mem(&b, 0xF3u, 0, 0x11u, 0, R_R8, 8);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x72: /* frem：交解释器 */
                emit_deopt_at(&b, pc);
                break;
            case 0x63: case 0x67: case 0x6b: case 0x6f: {
                emit_check_pop(&b, 4, pc);
                emit_stack_slot_addr(&b, R_R8, -4);
                emit_expect_kind(&b, R_R8, 0, VAL_DOUBLE, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_expect_kind(&b, R_R8, 32, VAL_DOUBLE, pc);
                emit_expect_kind(&b, R_R8, 48, VAL_TOP, pc);
                emit_sse_mem(&b, 0xF2u, 0, 0x10u, 0, R_R8, 8);
                emit_sse_mem(&b, 0xF2u, 0, 0x10u, 1, R_R8, 40);
                uint8_t sseop = op == 0x63u ? 0x58u : op == 0x67u ? 0x5Cu
                              : op == 0x6bu ? 0x59u : 0x5Eu;
                emit_sse_rr(&b, 0xF2u, sseop, 0, 1);
                emit_sse_mem(&b, 0xF2u, 0, 0x11u, 0, R_R8, 8);
                emit_sub_imm(&b, 0, R_R15, 2);
                break;
            }
            case 0x73: /* drem：交解释器 */
                emit_deopt_at(&b, pc);
                break;
            /* ===== 一元取负 ===== */
            case 0x74: { /* ineg */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_load32(&b, R_RAX, R_R8, 8);
                emit_neg_r(&b, 0, R_RAX);
                emit_store32(&b, R_R8, 8, R_RAX);
                break;
            }
            case 0x75: { /* lneg */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_load64(&b, R_RAX, R_R8, 8);
                emit_neg_r(&b, 1, R_RAX);
                emit_store64(&b, R_R8, 8, R_RAX);
                break;
            }
            case 0x76: { /* fneg：翻转符号位 */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_FLOAT, pc);
                emit_load32(&b, R_RAX, R_R8, 8);
                emit_mov_ri32(&b, R_RDX, (int32_t)0x80000000u);
                emit_alu_rr(&b, 0, 0x33u, R_RAX, R_RDX);
                emit_store32(&b, R_R8, 8, R_RAX);
                break;
            }
            case 0x77: { /* dneg */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_DOUBLE, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_load64(&b, R_RAX, R_R8, 8);
                emit_mov_ri64(&b, R_RDX, 0x8000000000000000ULL);
                emit_alu_rr(&b, 1, 0x33u, R_RAX, R_RDX);
                emit_store64(&b, R_R8, 8, R_RAX);
                break;
            }
            case 0x84: { /* iinc */
                uint16_t slot = (uint16_t)code[pc + 1u];
                int8_t delta = (int8_t)code[pc + 2u];
                if (slot >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_expect_kind(&b, R_R13, (int32_t)slot * 16, VAL_INT, pc);
                emit_add_mem_imm32(&b, R_R13, (int32_t)slot * 16 + 8, delta);
                break;
            }
            /* ===== 类型转换 ===== */
            case 0x85: { /* i2l */
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_load32_sxd(&b, R_RAX, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_LONG);
                emit_store64(&b, R_R8, 8, R_RAX);
                emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                emit_store32_imm(&b, R_R8, 24, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x86: { /* i2f */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_sse_cvtsi2f(&b, 0xF3u, 0, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_FLOAT);
                emit_sse_mem(&b, 0xF3u, 0, 0x11u, 0, R_R8, 8);
                break;
            }
            case 0x87: { /* i2d */
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_sse_cvtsi2f(&b, 0xF2u, 0, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_DOUBLE);
                emit_sse_mem(&b, 0xF2u, 0, 0x11u, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                emit_store32_imm(&b, R_R8, 24, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x88: { /* l2i */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_load32(&b, R_RAX, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                emit_store32(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x89: { /* l2f */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_sse_cvtsi2f(&b, 0xF3u, 1, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_FLOAT);
                emit_sse_mem(&b, 0xF3u, 0, 0x11u, 0, R_R8, 8);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x8a: { /* l2d */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_sse_cvtsi2f(&b, 0xF2u, 1, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_DOUBLE);
                emit_sse_mem(&b, 0xF2u, 0, 0x11u, 0, R_R8, 8);
                break;
            }
            case 0x8b: { /* f2i */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_FLOAT, pc);
                emit_sse_cvtt2si(&b, 0xF3u, 0, R_RAX, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                emit_store32(&b, R_R8, 8, R_RAX);
                break;
            }
            case 0x8c: { /* f2l */
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_FLOAT, pc);
                emit_sse_cvtt2si(&b, 0xF3u, 1, R_RAX, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_LONG);
                emit_store64(&b, R_R8, 8, R_RAX);
                emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                emit_store32_imm(&b, R_R8, 24, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x8d: { /* f2d */
                emit_check_push1(&b, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_FLOAT, pc);
                emit_sse_cvt_width(&b, 0xF3u, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_DOUBLE);
                emit_sse_mem(&b, 0xF2u, 0, 0x11u, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                emit_store32_imm(&b, R_R8, 24, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x8e: { /* d2i */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_DOUBLE, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_sse_cvtt2si(&b, 0xF2u, 0, R_RAX, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                emit_store32(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x8f: { /* d2l */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_DOUBLE, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_sse_cvtt2si(&b, 0xF2u, 1, R_RAX, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_LONG);
                emit_store64(&b, R_R8, 8, R_RAX);
                break;
            }
            case 0x90: { /* d2f */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_DOUBLE, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_sse_cvt_width(&b, 0xF2u, 0, R_R8, 8);
                emit_store_u8_imm(&b, R_R8, 0, VAL_FLOAT);
                emit_sse_mem(&b, 0xF3u, 0, 0x11u, 0, R_R8, 8);
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }
            case 0x91: case 0x92: case 0x93: { /* i2b / i2c / i2s */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                if (op == 0x91u) emit_loadsx8(&b, R_RAX, R_R8, 8);
                else if (op == 0x92u) emit_loadzx16(&b, R_RAX, R_R8, 8);
                else emit_loadsx16(&b, R_RAX, R_R8, 8);
                emit_store32(&b, R_R8, 8, R_RAX);
                break;
            }

            /* ===== 比较 ===== */
            case 0x94: { /* lcmp */
                emit_check_pop(&b, 4, pc);
                emit_stack_slot_addr(&b, R_R8, -4);
                emit_expect_kind(&b, R_R8, 0, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                emit_expect_kind(&b, R_R8, 32, VAL_LONG, pc);
                emit_expect_kind(&b, R_R8, 48, VAL_TOP, pc);
                emit_load64(&b, R_RAX, R_R8, 8);
                emit_load64(&b, R_RCX, R_R8, 40);
                emit_mov_ri32(&b, R_R9, 0);
                emit_mov_ri32(&b, R_R10, 0);
                emit_alu_rr(&b, 1, 0x3Bu, R_RAX, R_RCX);
                emit_setcc(&b, CC_G, R_R9);
                emit_setcc(&b, CC_L, R_R10);
                emit_mov_rr32(&b, R_RAX, R_R9);
                emit_alu_rr(&b, 0, 0x2Bu, R_RAX, R_R10);
                emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                emit_store32(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 3);
                break;
            }
            case 0x95: case 0x96: case 0x97: case 0x98: { /* fcmpl/fcmpg/dcmpl/dcmpg */
                int is_dbl = (op >= 0x97u);
                int nan_val = (op == 0x95u || op == 0x97u) ? -1 : 1;
                if (is_dbl) {
                    emit_check_pop(&b, 4, pc);
                    emit_stack_slot_addr(&b, R_R8, -4);
                    emit_expect_kind(&b, R_R8, 0, VAL_DOUBLE, pc);
                    emit_expect_kind(&b, R_R8, 16, VAL_TOP, pc);
                    emit_expect_kind(&b, R_R8, 32, VAL_DOUBLE, pc);
                    emit_expect_kind(&b, R_R8, 48, VAL_TOP, pc);
                    emit_sse_mem(&b, 0xF2u, 0, 0x10u, 0, R_R8, 8);
                    emit_sse_mem(&b, 0xF2u, 0, 0x10u, 1, R_R8, 40);
                    emit_sse_rr(&b, 0x66u, 0x2Fu, 0, 1);
                } else {
                    emit_check_pop(&b, 2, pc);
                    emit_stack_slot_addr(&b, R_R8, -2);
                    emit_expect_kind(&b, R_R8, 0, VAL_FLOAT, pc);
                    emit_expect_kind(&b, R_R8, 16, VAL_FLOAT, pc);
                    emit_sse_mem(&b, 0xF3u, 0, 0x10u, 0, R_R8, 8);
                    emit_sse_mem(&b, 0xF3u, 0, 0x10u, 1, R_R8, 24);
                    emit_sse_rr(&b, 0, 0x2Fu, 0, 1);
                }
                uint32_t jp_nan = emit_jcc_placeholder(&b, CC_P);
                uint32_t jb_less = emit_jcc_placeholder(&b, CC_B);
                uint32_t ja_greater = emit_jcc_placeholder(&b, CC_A);
                emit_mov_ri32(&b, R_RAX, 0);
                uint32_t jd0 = emit_jmp_placeholder(&b);
                bind_here(&b, jb_less);
                emit_mov_ri32(&b, R_RAX, -1);
                uint32_t jd1 = emit_jmp_placeholder(&b);
                bind_here(&b, ja_greater);
                emit_mov_ri32(&b, R_RAX, 1);
                uint32_t jd2 = emit_jmp_placeholder(&b);
                bind_here(&b, jp_nan);
                emit_mov_ri32(&b, R_RAX, nan_val);
                bind_here(&b, jd0);
                bind_here(&b, jd1);
                bind_here(&b, jd2);
                emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                emit_store32(&b, R_R8, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, is_dbl ? 3 : 1);
                break;
            }

            /* ===== 条件分支 ===== */
            case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: {
                int32_t off = (int16_t)vm_u2(code + pc + 1u);
                int32_t target = (int32_t)pc + off;
                if (target < 0 || (uint32_t)target >= bc_len || !valid_pc[(uint32_t)target]) {
                    emit_deopt_at(&b, pc);
                    break;
                }
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_lea_r15_add(&b, -1);
                emit_load32(&b, R_RAX, R_R8, 8);
                emit_test_rr(&b, 0, R_RAX, R_RAX);
                static const uint8_t if_cc[6] = { CC_E, CC_NE, CC_L, CC_GE, CC_G, CC_LE };
                emit_bc_cond_jump(&b, if_cc[op - 0x99u], pc, (uint32_t)target);
                break;
            }
            case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: {
                int32_t off = (int16_t)vm_u2(code + pc + 1u);
                int32_t target = (int32_t)pc + off;
                if (target < 0 || (uint32_t)target >= bc_len || !valid_pc[(uint32_t)target]) {
                    emit_deopt_at(&b, pc);
                    break;
                }
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_expect_kind(&b, R_R8, 16, VAL_INT, pc);
                emit_lea_r15_add(&b, -2);
                emit_load32(&b, R_RAX, R_R8, 8);
                emit_load32(&b, R_RCX, R_R8, 24);
                emit_alu_rr(&b, 0, 0x3Bu, R_RAX, R_RCX);
                static const uint8_t ic_cc[6] = { CC_E, CC_NE, CC_L, CC_GE, CC_G, CC_LE };
                emit_bc_cond_jump(&b, ic_cc[op - 0x9fu], pc, (uint32_t)target);
                break;
            }
            case 0xa5: case 0xa6: { /* if_acmpeq / if_acmpne */
                int32_t off = (int16_t)vm_u2(code + pc + 1u);
                int32_t target = (int32_t)pc + off;
                if (target < 0 || (uint32_t)target >= bc_len || !valid_pc[(uint32_t)target]) {
                    emit_deopt_at(&b, pc);
                    break;
                }
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_lea_r15_add(&b, -2);
                emit_load_u8(&b, R_RAX, R_R8, 0);   /* av.kind */
                emit_load_u8(&b, R_RCX, R_R8, 16);  /* bv.kind */
                emit_load32(&b, R_RDX, R_R8, 8);    /* av.data */
                emit_load32(&b, R_R9, R_R8, 24);    /* bv.data */
                emit_mov_ri32(&b, R_R10, 0);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_NULL);
                uint32_t not_null_a = emit_jcc_placeholder(&b, CC_NE);
                emit_cmp_r_imm(&b, 0, R_RCX, VAL_NULL);
                uint32_t same_lbl = emit_jcc_placeholder(&b, CC_E); /* 双方皆 null */
                bind_here(&b, not_null_a);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_REF);
                uint32_t cmp_done1 = emit_jcc_placeholder(&b, CC_NE);
                emit_cmp_r_imm(&b, 0, R_RCX, VAL_REF);
                uint32_t cmp_done2 = emit_jcc_placeholder(&b, CC_NE);
                emit_alu_rr(&b, 0, 0x3Bu, R_RDX, R_R9);
                uint32_t cmp_done3 = emit_jcc_placeholder(&b, CC_NE);
                bind_here(&b, same_lbl);
                emit_mov_ri32(&b, R_R10, 1);
                bind_here(&b, cmp_done1);
                bind_here(&b, cmp_done2);
                bind_here(&b, cmp_done3);
                emit_test_rr(&b, 0, R_R10, R_R10);
                emit_bc_cond_jump(&b, op == 0xa5u ? CC_NE : CC_E, pc, (uint32_t)target);
                break;
            }
            case 0xa7: { /* goto */
                int32_t off = (int16_t)vm_u2(code + pc + 1u);
                int32_t target = (int32_t)pc + off;
                if (target < 0 || (uint32_t)target >= bc_len || !valid_pc[(uint32_t)target]) {
                    emit_deopt_at(&b, pc);
                } else {
                    emit_bc_uncond_jump(&b, pc, (uint32_t)target);
                }
                break;
            }
            case 0xa8: case 0xa9: case 0xc9: /* jsr / ret / jsr_w：遗产路径交解释器 */
                emit_deopt_at(&b, pc);
                break;
            case 0xc8: { /* goto_w */
                int32_t off = (int32_t)vm_u4(code + pc + 1u);
                int64_t target64 = (int64_t)(int32_t)pc + (int64_t)off;
                if (target64 < 0 || target64 >= (int64_t)bc_len || !valid_pc[(uint32_t)target64]) {
                    emit_deopt_at(&b, pc);
                } else {
                    emit_bc_uncond_jump(&b, pc, (uint32_t)target64);
                }
                break;
            }
            case 0xaa: case 0xab: { /* tableswitch / lookupswitch */
                uint32_t sp = (pc + 4u) & ~3u;
                int64_t def64 = (int64_t)(int32_t)pc + (int64_t)(int32_t)vm_u4(code + sp);
                int fast_ok = def64 >= 0 && def64 < (int64_t)bc_len &&
                              valid_pc[(uint32_t)def64] && sp + 8u <= bc_len;
                uint32_t *targets = NULL;
                uint32_t cnt = 0;
                if (fast_ok && op == 0xaau) {
                    int32_t low = (int32_t)vm_u4(code + sp + 4u);
                    int32_t high = (int32_t)vm_u4(code + sp + 8u);
                    int64_t c64 = (int64_t)high - (int64_t)low + 1;
                    if (c64 <= 0 || c64 > 65536 || sp + 12u + (uint64_t)c64 * 4u > bc_len) {
                        fast_ok = 0;
                    } else {
                        cnt = (uint32_t)c64;
                        targets = (uint32_t *)malloc((size_t)cnt * sizeof(uint32_t));
                        if (!targets) fast_ok = 0;
                        for (uint32_t i = 0; fast_ok && i < cnt; i++) {
                            int64_t t = (int64_t)(int32_t)pc +
                                        (int64_t)(int32_t)vm_u4(code + sp + 12u + i * 4u);
                            if (t < 0 || t >= (int64_t)bc_len || !valid_pc[(uint32_t)t])
                                fast_ok = 0;
                            else
                                targets[i] = (uint32_t)t;
                        }
                        if (!fast_ok) { free(targets); targets = NULL; }
                    }
                } else if (fast_ok && op == 0xabu) {
                    int32_t np = (int32_t)vm_u4(code + sp + 4u);
                    if (np < 0 || np > 65536 || sp + 8u + (uint64_t)np * 8u > bc_len) {
                        fast_ok = 0;
                    } else {
                        cnt = (uint32_t)np;
                        targets = cnt ? (uint32_t *)malloc((size_t)cnt * sizeof(uint32_t)) : NULL;
                        if (cnt && !targets) fast_ok = 0;
                        int32_t prev = 0;
                        for (uint32_t i = 0; fast_ok && i < cnt; i++) {
                            int32_t match = (int32_t)vm_u4(code + sp + 8u + i * 8u);
                            int64_t t = (int64_t)(int32_t)pc +
                                        (int64_t)(int32_t)vm_u4(code + sp + 12u + i * 8u);
                            if (i > 0 && match <= prev) fast_ok = 0;
                            if (t < 0 || t >= (int64_t)bc_len || !valid_pc[(uint32_t)t])
                                fast_ok = 0;
                            prev = match;
                            if (fast_ok) targets[i] = (uint32_t)t;
                        }
                        if (!fast_ok) { free(targets); targets = NULL; }
                    }
                }

                if (!fast_ok) {
                    /* 非法 switch 表：交解释器逐条校验/报错 */
                    emit_store32(&b, R_R12, OFF_FRAME_SP, R_R15);
                    emit_mov_rr64(&b, R_RCX, R_R12);
                    emit_mov_ri64(&b, R_RDX, (uint64_t)(uintptr_t)cm);
                    emit_mov_ri32(&b, R_R8, (int32_t)pc);
                    emit_mov_ri64(&b, R_RAX, (uint64_t)(uintptr_t)
                                  (op == 0xaau ? (const void *)csit_rt_tableswitch
                                               : (const void *)csit_rt_lookupswitch));
                    emit_call_reg(&b, R_RAX);
                    emit_test_rr(&b, 1, R_RAX, R_RAX);
                    uint32_t sw_ok = emit_jcc_placeholder(&b, CC_NE);
                    emit_deopt_at(&b, pc);
                    bind_here(&b, sw_ok);
                    emit_load32_sxd(&b, R_R15, R_R12, OFF_FRAME_SP);
                    emit_jmp_reg(&b, R_RAX);
                    break;
                }

                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_lea_r15_add(&b, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_INT, pc);
                emit_load32(&b, R_RAX, R_R8, 8); /* key */
                if (op == 0xaau) {
                    int32_t low = (int32_t)vm_u4(code + sp + 4u);
                    emit_sub_imm(&b, 0, R_RAX, low);
                    emit_cmp_r_imm(&b, 0, R_RAX, (int32_t)cnt - 1);
                    emit_bc_cond_jump(&b, CC_A, pc, (uint32_t)def64);
                    uint32_t lea_disp = emit_lea_rip_placeholder(&b, R_RDX);
                    emit_lea64_sib(&b, R_RCX, R_RDX, R_RAX, 2, 0);
                    emit_load32_sxd(&b, R_RAX, R_RCX, 0);
                    emit_alu_rr(&b, 1, 0x03u, R_RAX, R_RDX);
                    emit_jmp_reg(&b, R_RAX);
                    uint32_t table_off = b.len;
                    patch_i32(&b, lea_disp, (int32_t)(table_off - (lea_disp + 4u)));
                    for (uint32_t i = 0; i < cnt; i++) emit_u32(&b, 0);
                    if (csit_switch_tab_add(&swtabs, &nswtabs, &swtabs_cap,
                                            table_off, table_off, 4, cnt, targets) != 0) {
                        free(targets); b.oom = 1;
                    }
                } else if (cnt == 0) {
                    emit_bc_uncond_jump(&b, pc, (uint32_t)def64);
                    free(targets);
                } else {
                    emit_mov_ri32(&b, R_RCX, 0);          /* lo */
                    emit_mov_ri32(&b, R_RDX, (int32_t)cnt - 1); /* hi */
                    uint32_t lea_disp = emit_lea_rip_placeholder(&b, R_R10);
                    uint32_t loop_off = b.len;
                    emit_alu_rr(&b, 0, 0x3Bu, R_RCX, R_RDX); /* cmp lo, hi */
                    emit_bc_cond_jump(&b, CC_G, pc, (uint32_t)def64);
                    emit_mov_rr32(&b, R_R8, R_RCX);
                    emit_alu_rr(&b, 0, 0x03u, R_R8, R_RDX);
                    emit_sar_imm32(&b, R_R8, 1);
                    emit_lea64_sib(&b, R_R9, R_R10, R_R8, 3, 0); /* &pair[mid] */
                    emit_load32(&b, R_R11, R_R9, 0);
                    emit_alu_rr(&b, 0, 0x3Bu, R_RAX, R_R11); /* cmp key, match */
                    uint32_t je_found = emit_jcc_placeholder(&b, CC_E);
                    uint32_t jl_left = emit_jcc_placeholder(&b, CC_L);
                    emit_mov_rr32(&b, R_RCX, R_R8);
                    emit_add_imm(&b, 0, R_RCX, 1);
                    uint32_t jmp_loop1 = emit_jmp_placeholder(&b);
                    patch_i32(&b, jmp_loop1, (int32_t)((int64_t)loop_off - ((int64_t)jmp_loop1 + 4)));
                    uint32_t left_off = b.len;
                    patch_i32(&b, jl_left, (int32_t)((int64_t)left_off - ((int64_t)jl_left + 4)));
                    emit_mov_rr32(&b, R_RDX, R_R8);
                    emit_sub_imm(&b, 0, R_RDX, 1);
                    uint32_t jmp_loop2 = emit_jmp_placeholder(&b);
                    patch_i32(&b, jmp_loop2, (int32_t)((int64_t)loop_off - ((int64_t)jmp_loop2 + 4)));
                    uint32_t found_off = b.len;
                    patch_i32(&b, je_found, (int32_t)((int64_t)found_off - ((int64_t)je_found + 4)));
                    emit_load32_sxd(&b, R_RAX, R_R9, 4);
                    emit_alu_rr(&b, 1, 0x03u, R_RAX, R_R10);
                    emit_jmp_reg(&b, R_RAX);
                    uint32_t table_off = b.len;
                    patch_i32(&b, lea_disp, (int32_t)(table_off - (lea_disp + 4u)));
                    for (uint32_t i = 0; i < cnt; i++) {
                        emit_u32(&b, (uint32_t)vm_u4(code + sp + 8u + i * 8u));
                        emit_u32(&b, 0);
                    }
                    if (csit_switch_tab_add(&swtabs, &nswtabs, &swtabs_cap,
                                            table_off, table_off + 4u, 8, cnt, targets) != 0) {
                        free(targets); b.oom = 1;
                    }
                }
                break;
            }
            case 0xc6: case 0xc7: { /* ifnull / ifnonnull */
                int32_t off = (int16_t)vm_u2(code + pc + 1u);
                int32_t target = (int32_t)pc + off;
                if (target < 0 || (uint32_t)target >= bc_len || !valid_pc[(uint32_t)target]) {
                    emit_deopt_at(&b, pc);
                    break;
                }
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_lea_r15_add(&b, -1);
                emit_load_u8(&b, R_RAX, R_R8, 0);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_NULL);
                emit_bc_cond_jump(&b, op == 0xc6u ? CC_E : CC_NE, pc, (uint32_t)target);
                break;
            }

            /* ===== 返回 ===== */
            case 0xb1: { /* return */
                CsitSlowJmps slow;
                slow.n = 0;
                if (csit_iret_enabled()) emit_inline_return_void(&b, &slow);
                uint32_t slow_off = b.len;
                for (int si = 0; si < slow.n; si++) {
                    patch_i32(&b, slow.off[si],
                              (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
                }
                emit_call_exit_helper(&b, (const void *)csit_rt_return_void, 0, 0);
                break;
            }
            case 0xac: case 0xae: case 0xb0: { /* ireturn / freturn / areturn */
                CsitSlowJmps slow;
                slow.n = 0;
                if (csit_iret_enabled()) emit_inline_return_value(&b, &slow);
                uint32_t slow_off = b.len;
                for (int si = 0; si < slow.n; si++) {
                    patch_i32(&b, slow.off[si],
                              (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
                }
                emit_call_exit_helper(&b, (const void *)csit_rt_return_val, 1, (uint64_t)op);
                break;
            }
            case 0xad: /* lreturn */
                emit_call_exit_helper(&b, (const void *)csit_rt_return_long, 0, 0);
                break;
            case 0xaf: /* dreturn */
                emit_call_exit_helper(&b, (const void *)csit_rt_return_double, 0, 0);
                break;

            /* ===== 字段访问（内联快路径，条件不满足时回退解释器） ===== */
            case 0xb2: { /* getstatic */
                uint16_t idx = vm_u2(code + pc + 1u);
                (void)csit_prepare_field(vm, owner, idx, 1);
                /* 包装类型 TYPE 字段（Integer.TYPE/Void.TYPE 等）由解释器按类名合成 Class
                   对象，从不写回 CpFieldRes；编译期同样合成，避免每条执行都回退解释器。 */
                {
                    const char *fn = ref_name(cf, idx);
                    if (fn && strcmp(fn, "TYPE") == 0) {
                        const char *on = cf_ref_class_name(cf, idx);
                        const char *bin = NULL;
                        if (on && on[0] == 'j' && on[1] == 'a') {
                            if (strcmp(on, "java/lang/Integer") == 0) bin = "int";
                            else if (strcmp(on, "java/lang/Long") == 0) bin = "long";
                            else if (strcmp(on, "java/lang/Float") == 0) bin = "float";
                            else if (strcmp(on, "java/lang/Double") == 0) bin = "double";
                            else if (strcmp(on, "java/lang/Boolean") == 0) bin = "boolean";
                            else if (strcmp(on, "java/lang/Byte") == 0) bin = "byte";
                            else if (strcmp(on, "java/lang/Character") == 0) bin = "char";
                            else if (strcmp(on, "java/lang/Short") == 0) bin = "short";
                            else if (strcmp(on, "java/lang/Void") == 0) bin = "void";
                        }
                        if (bin) {
                            int h = intern_class_obj(vm, bin);
                            if (h >= 0) {
                                emit_push_const1(&b, VAL_REF, h, pc);
                                break;
                            }
                        }
                    }
                }
                CpFieldRes *fr = cp_field_slot(owner, idx);
                if (!fr) { emit_deopt_at(&b, pc); break; }
                emit_check_push2(&b, pc);
                emit_mov_ri64(&b, R_R8, (uint64_t)(uintptr_t)fr);
                emit_cmp_mem_u8(&b, R_R8, OFF_FR_STATE, 1);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_cmp_mem_u8(&b, R_R8, OFF_FR_IS_STATIC, 0);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_load64(&b, R_R9, R_R8, OFF_FR_DECL);
                emit_test_rr(&b, 1, R_R9, R_R9);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_cmp_mem_i32(&b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_load64(&b, R_R9, R_R9, OFF_LC_STATICS);
                emit_test_rr(&b, 1, R_R9, R_R9);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_load32_sxd(&b, R_RDX, R_R8, OFF_FR_SLOT);
                emit_shl_imm(&b, 1, R_RDX, 4);
                emit_alu_rr(&b, 1, 0x03u, R_R9, R_RDX); /* r9 = &statics[slot] */
                emit_stack_slot_addr(&b, R_RAX, 0);
                emit_load_u8(&b, R_RCX, R_R9, 0); /* sv->kind */
                emit_cmp_r_imm(&b, 0, R_RCX, VAL_LONG);
                uint32_t gs_long = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RCX, VAL_DOUBLE);
                uint32_t gs_dbl = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RCX, VAL_FLOAT);
                uint32_t gs_s1 = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RCX, VAL_NULL);
                uint32_t gs_s2 = emit_jcc_placeholder(&b, CC_BE);
                emit_deopt_at(&b, pc);
                bind_here(&b, gs_s1);
                bind_here(&b, gs_s2);
                emit_store_u8_reg(&b, R_RAX, 0, R_RCX);
                emit_load32(&b, R_RDX, R_R9, 8);
                emit_store32(&b, R_RAX, 8, R_RDX);
                emit_add_imm(&b, 0, R_R15, 1);
                uint32_t gs_done = emit_jmp_placeholder(&b);
                bind_here(&b, gs_long);
                bind_here(&b, gs_dbl);
                emit_store_u8_reg(&b, R_RAX, 0, R_RCX);
                emit_load64(&b, R_RDX, R_R9, 8);
                emit_store64(&b, R_RAX, 8, R_RDX);
                emit_store_u8_imm(&b, R_RAX, 16, VAL_TOP);
                emit_store32_imm(&b, R_RAX, 24, 0);
                emit_add_imm(&b, 0, R_R15, 2);
                bind_here(&b, gs_done);
                break;
            }
            case 0xb3: { /* putstatic */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpFieldRes *fr = csit_prepare_field(vm, owner, idx, 1);
                if (!fr) { emit_deopt_at(&b, pc); break; }
                emit_mov_ri64(&b, R_R8, (uint64_t)(uintptr_t)fr);
                emit_cmp_mem_u8(&b, R_R8, OFF_FR_STATE, 1);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_cmp_mem_u8(&b, R_R8, OFF_FR_IS_STATIC, 0);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_load64(&b, R_R9, R_R8, OFF_FR_DECL);
                emit_test_rr(&b, 1, R_R9, R_R9);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_cmp_mem_i32(&b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_load64(&b, R_R9, R_R9, OFF_LC_STATICS);
                emit_test_rr(&b, 1, R_R9, R_R9);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_load32_sxd(&b, R_RDX, R_R8, OFF_FR_SLOT);
                emit_shl_imm(&b, 1, R_RDX, 4);
                emit_alu_rr(&b, 1, 0x03u, R_R9, R_RDX); /* r9 = &statics[slot] */
                emit_load_u8(&b, R_RAX, R_R8, OFF_FR_KIND);
                emit_cmp_r_imm(&b, 0, R_RAX, 'J');
                uint32_t ps_long = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RAX, 'D');
                uint32_t ps_dbl = emit_jcc_placeholder(&b, CC_E);
                /* 单槽 */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R10, -1);
                emit_load_u8(&b, R_RCX, R_R10, 0);
                emit_store_u8_reg(&b, R_R9, 0, R_RCX);
                emit_load32(&b, R_RCX, R_R10, 8);
                emit_store32(&b, R_R9, 8, R_RCX);
                emit_sub_imm(&b, 0, R_R15, 1);
                uint32_t ps_done = emit_jmp_placeholder(&b);
                /* 宽槽 */
                bind_here(&b, ps_long);
                bind_here(&b, ps_dbl);
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R10, -2);
                emit_expect_kind(&b, R_R10, 16, VAL_TOP, pc);
                emit_cmp_r_imm(&b, 0, R_RAX, 'J');
                uint32_t ps_w_dbl = emit_jcc_placeholder(&b, CC_NE);
                emit_expect_kind(&b, R_R10, 0, VAL_LONG, pc);
                emit_store_u8_imm(&b, R_R9, 0, VAL_LONG);
                uint32_t ps_w_done = emit_jmp_placeholder(&b);
                bind_here(&b, ps_w_dbl);
                emit_expect_kind(&b, R_R10, 0, VAL_DOUBLE, pc);
                emit_store_u8_imm(&b, R_R9, 0, VAL_DOUBLE);
                bind_here(&b, ps_w_done);
                emit_load64(&b, R_RDX, R_R10, 8);
                emit_store64(&b, R_R9, 8, R_RDX);
                emit_store_u8_imm(&b, R_R9, 16, VAL_TOP);
                emit_store32_imm(&b, R_R9, 24, 0);
                emit_sub_imm(&b, 0, R_R15, 2);
                bind_here(&b, ps_done);
                break;
            }
            case 0xb4: { /* getfield */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpFieldRes *fr = csit_prepare_field(vm, owner, idx, 0);
                char gfk_ready = csit_field_kind(owner, idx, fr);
                if (!fr || !gfk_ready) { emit_deopt_at(&b, pc); break; }
                emit_check_pop(&b, 1, pc);
                emit_check_push1(&b, pc); /* 宽字段结果需额外一槽 */
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc); /* rax = Obj* */
                emit_mov_ri64(&b, R_R9, (uint64_t)(uintptr_t)fr);
                emit_cmp_mem_u8(&b, R_R9, OFF_FR_STATE, 1);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_cmp_mem_u8(&b, R_R9, OFF_FR_IS_STATIC, 0);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_load32_sxd(&b, R_RDX, R_R9, OFF_FR_SLOT);
                emit_test_rr(&b, 1, R_RDX, R_RDX);
                emit_jcc_deopt(&b, CC_S, pc);
                emit_load64(&b, R_RCX, R_RAX, OFF_OBJ_SLOTS);
                emit_test_rr(&b, 1, R_RCX, R_RCX);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_cmp_mem_r32(&b, R_RDX, R_RAX, OFF_OBJ_SLOT_COUNT);
                emit_jcc_deopt(&b, CC_GE, pc);
                emit_shl_imm(&b, 1, R_RDX, 3); /* 无标签 8 字节槽 */
                emit_alu_rr(&b, 1, 0x03u, R_RCX, R_RDX); /* rcx = &slots[slot] */
                char gfk = gfk_ready;
                if (gfk == 'J' || gfk == 'D') {
                    emit_load64(&b, R_RDX, R_RCX, 0);
                    emit_store_u8_imm(&b, R_R8, 0, gfk == 'J' ? VAL_LONG : VAL_DOUBLE);
                    emit_store64(&b, R_R8, 8, R_RDX);
                    emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                    emit_store32_imm(&b, R_R8, 24, 0);
                    emit_add_imm(&b, 0, R_R15, 1);
                } else if (gfk == 'F') {
                    emit_load32(&b, R_RDX, R_RCX, 0);
                    emit_store_u8_imm(&b, R_R8, 0, VAL_FLOAT);
                    emit_store32(&b, R_R8, 8, R_RDX);
                } else if (gfk == 'L' || gfk == '[') {
                    emit_load32(&b, R_RDX, R_RCX, 0);
                    emit_cmp_r_imm(&b, 0, R_RDX, (int32_t)INST_SLOT_NULL_REF);
                    uint32_t gf_null = emit_jcc_placeholder(&b, CC_E);
                    emit_store_u8_imm(&b, R_R8, 0, VAL_REF);
                    emit_store32(&b, R_R8, 8, R_RDX);
                    uint32_t gf_nulldone = emit_jmp_placeholder(&b);
                    bind_here(&b, gf_null);
                    emit_store_u8_imm(&b, R_R8, 0, VAL_NULL);
                    emit_store32_imm(&b, R_R8, 8, 0);
                    bind_here(&b, gf_nulldone);
                } else {
                    emit_load32(&b, R_RDX, R_RCX, 0);
                    emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                    emit_store32(&b, R_R8, 8, R_RDX);
                }
                break;
            }
            case 0xb5: { /* putfield */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpFieldRes *fr = csit_prepare_field(vm, owner, idx, 0);
                char pfk = csit_field_kind(owner, idx, fr);
                if (!fr || !pfk) { emit_deopt_at(&b, pc); break; }
                emit_mov_ri64(&b, R_R9, (uint64_t)(uintptr_t)fr);
                emit_cmp_mem_u8(&b, R_R9, OFF_FR_STATE, 1);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_cmp_mem_u8(&b, R_R9, OFF_FR_IS_STATIC, 0);
                emit_jcc_deopt(&b, CC_NE, pc);
                int pf_wide = (pfk == 'J' || pfk == 'D');
                emit_check_pop(&b, pf_wide ? 3 : 2, pc);
                emit_stack_slot_addr(&b, R_R8, pf_wide ? -3 : -2);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
                if (pf_wide) {
                    emit_expect_kind(&b, R_R8, 16, pfk == 'J' ? VAL_LONG : VAL_DOUBLE, pc);
                    emit_expect_kind(&b, R_R8, 32, VAL_TOP, pc);
                }
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc);
                emit_load32_sxd(&b, R_RDX, R_R9, OFF_FR_SLOT);
                emit_test_rr(&b, 1, R_RDX, R_RDX);
                emit_jcc_deopt(&b, CC_S, pc);
                emit_load64(&b, R_RCX, R_RAX, OFF_OBJ_SLOTS);
                emit_test_rr(&b, 1, R_RCX, R_RCX);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_cmp_mem_r32(&b, R_RDX, R_RAX, OFF_OBJ_SLOT_COUNT);
                emit_jcc_deopt(&b, CC_GE, pc);
                emit_shl_imm(&b, 1, R_RDX, 3); /* 无标签 8 字节槽 */
                emit_alu_rr(&b, 1, 0x03u, R_RCX, R_RDX);
                int32_t voff = pf_wide ? 24 : 24;
                if (pf_wide) {
                    emit_load64(&b, R_RAX, R_R8, voff);
                    emit_store64(&b, R_RCX, 0, R_RAX);
                    emit_sub_imm(&b, 0, R_R15, 3);
                } else if (pfk == 'L' || pfk == '[') {
                    emit_load_u8(&b, R_RAX, R_R8, 16);
                    emit_cmp_r_imm(&b, 0, R_RAX, VAL_NULL);
                    uint32_t pf_null = emit_jcc_placeholder(&b, CC_E);
                    emit_load32(&b, R_RAX, R_R8, 24);
                    emit_store32(&b, R_RCX, 0, R_RAX);
                    uint32_t pf_refdone = emit_jmp_placeholder(&b);
                    bind_here(&b, pf_null);
                    emit_store32_imm(&b, R_RCX, 0, (int32_t)INST_SLOT_NULL_REF);
                    bind_here(&b, pf_refdone);
                    emit_sub_imm(&b, 0, R_R15, 2);
                } else {
                    emit_load32(&b, R_RAX, R_R8, voff);
                    emit_store32(&b, R_RCX, 0, R_RAX);
                    emit_sub_imm(&b, 0, R_R15, 2);
                }
                break;
            }

            /* ===== 方法调用 ===== */
            case 0xb6: case 0xb7: case 0xb8: case 0xb9: {
                uint16_t idx = vm_u2(code + pc + 1u);
                CpMethodRes *mr = cp_method_slot(owner, idx);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                const void *fn = op == 0xb6u ? (const void *)csit_rt_invokevirtual
                                : op == 0xb9u ? (const void *)csit_rt_invokeinterface
                                : op == 0xb7u ? (const void *)csit_rt_invokespecial
                                              : (const void *)csit_rt_invokestatic;
                uint32_t fast_end = 0;
                uint32_t triv_done = (uint32_t)-1;
                uint32_t hot_done = (uint32_t)-1;
                uint32_t str_done = (uint32_t)-1;
                uint32_t obj_done = (uint32_t)-1;
                const uint32_t site_start = b.len;
                const uint32_t site_fix0 = b.fix_n;
                const int site_oom0 = b.oom;
                const uint32_t site_budget = csit_site_budget();
                const uint32_t method_budget = csit_method_budget();
                const uint32_t method_cap = csit_method_cap();
                int budget_ok = (site_budget > 0 && method_budget > 0);
                if (method_cap && b.len >= method_cap) budget_ok = 0;
                if (method_budget && method_expand >= method_budget) budget_ok = 0;
                const int argc_cp = csit_cp_argc(owner, idx);
                const char *mdesc = NULL;
                const char *mname = ref_full(&owner->cf, idx, &mdesc);
                const char *oname = ref_owner_name(&owner->cf, idx);
                const int desc_argc = mdesc ? desc_arg_slots(mdesc) : -1;
                /* trivial 分派整套展开每站约 0.6~0.9KB；只有编译期已知目标确实是
                   trivial 微方法时才值得发射，否则大多数站点永远走不到这些分支。 */
                const int is_virt_call = (op == 0xb6u || op == 0xb9u);
                const int argc_est = argc_cp >= 0 ? argc_cp : (mr ? mr->argc : -1);
                int sfk_pre = SF_NONE, vff_pre = VFF_NONE;
                if (is_virt_call && oname && strcmp(oname, "java/lang/String") == 0) {
                    sfk_pre = csit_string_fast_kind_cp(oname, mname, mdesc, argc_est, op);
                    if (sfk_pre == SF_NONE)
                        vff_pre = csit_vfb_fast_kind_cp(oname, mname, mdesc, argc_est, op);
                }
                int direct = budget_ok && csit_can_direct(op, mr, argc_cp);
                /* 紧凑 String 接收者不是 OBJ_INSTANCE：未做特化的 String 方法总是落存根，
                   调用点上整套直呼守卫/建帧代码永远不会命中，直接不发射。 */
                if (direct && is_virt_call && oname && strcmp(oname, "java/lang/String") == 0 &&
                    sfk_pre == SF_NONE && vff_pre == VFF_NONE)
                    direct = 0;
                const MethodInfo *ctm = mr ? (is_virt_call ? mr->ic_m : mr->m) : NULL;
                if (mr) {
                    /* 刷新调用点缓存的目标入口指针：目标可能在本调用点首次编译后才被 CSIT 编译。 */
                    mr->ic_entry = cp_csit_entry(ctm);
                    if (mr->pic) {
                        for (int _pi = 0; _pi < CP_PIC_EXTRA; _pi++)
                            mr->pic->entry[_pi] = cp_csit_entry(mr->pic->m[_pi]);
                    }
                }
                const int ct_kind = ctm ? (int)ctm->trivial_kind : 0;
                const int want_triv = ctm && argc_est >= 0 && csit_triv_kind_inlineable(ct_kind) &&
                                      (ct_kind != 10 || (op != 0xb8u && desc_argc == 0));
                int triv_fast_dis = getenv("CSG_CSIT_NO_TRIV_FAST") != NULL;
                /* 紧凑 trivial 直路优先：只发很短的守卫链与零帧写回，不占完整直呼的预算。 */
                if (!triv_fast_dis && budget_ok && want_triv && (op == 0xb6u || op == 0xb8u || op == 0xb9u)) {
                    const int kind_exp = (op == 0xb8u) ? 2 : (op == 0xb9u ? 3 : 0);
                    uint32_t td = emit_trivial_fast_site(&b, mr, op, ctm, kind_exp, argc_est);
                    if (td != (uint32_t)-1) {
                        const uint32_t used = b.len - site_start;
                        if ((site_budget && used > site_budget) ||
                            (method_budget && method_expand + used > method_budget) ||
                            (method_cap && b.len > method_cap)) {
                            x64_rollback(&b, site_start, site_fix0, site_oom0);
                        } else {
                            method_expand += used;
                            g_csit_stat_inline_sites++;
                            emit_call_stay_helper(&b, fn, 1, (uint64_t)(uintptr_t)mr, 1, packed);
                            patch_i32(&b, td, (int32_t)((int64_t)b.len - ((int64_t)td + 4)));
                            break;
                        }
                    }
                }
                if (budget_ok && op == 0xb8u && mr) {
                    int hk = csit_hot_static_kind_cp(oname, mname, mdesc);
                    if (hk > 0)
                        hot_done = emit_hot_static_site(&b, mr, hk, desc_argc);
                }
                /* 零帧内联优先：极小纯算术方法（静态 / 单态虚调用或接口调用去虚拟化后）直接在调用点展开 */
                if (budget_ok && (op == 0xb8u || op == 0xb6u || op == 0xb9u) && mr && csit_direct_enabled() &&
                    mr->state == 1 &&
                    ((op == 0xb8u && mr->kind == 2 && mr->is_static) ||
                     ((op == 0xb6u || op == 0xb9u) &&
                      mr->kind == (op == 0xb9u ? 3 : 0) &&
                      mr->ic_m && mr->ic_decl && mr->ic_recv))) {
                    int inl = emit_inline_body_site(&b, mr, op, pc, fn, packed);
                    if (inl) {
                        const uint32_t used = b.len - site_start;
                        if ((site_budget && used > site_budget) ||
                            (method_budget && method_expand + used > method_budget)) {
                            x64_rollback(&b, site_start, site_fix0, site_oom0);
                            if (g_csit_stat_inline_sites > 0) g_csit_stat_inline_sites--;
                            emit_call_stay_helper(&b, fn, 1, (uint64_t)(uintptr_t)mr, 1, packed);
                        } else {
                            method_expand += used;
                        }
                        break;
                    }
                }
                if (direct) {
                    /* 直接调用序列：机器码内建帧 + call 被调方入口 + 正常返回原地继续。
                       任一条守卫不成立就跳到慢路径，语义仍与存放根完全一致。 */
                    CsitSlowJmps slow;
                    const int argc = argc_cp >= 0 ? argc_cp : mr->argc;
                    const int has_this = (op == 0xb8u) ? 0 : 1;
                    const int need = argc + has_this;
                    const int is_virt = (op == 0xb6u || op == 0xb9u);
                    slow.n = 0;
                    int _csfk = is_virt ? csit_string_fast_kind_cp(oname, mname, mdesc, argc, op) : SF_NONE;
                    int _cvff = (is_virt && _csfk == SF_NONE)
                                    ? csit_vfb_fast_kind_cp(oname, mname, mdesc, argc, op) : VFF_NONE;
                    int _cobjk = is_virt ? csit_object_fast_kind_cp(oname, mname, mdesc, argc) : 0;
                    int compact_ok = is_virt && argc_cp >= 0 && mr &&
                                     _csfk == SF_NONE && _cvff == VFF_NONE && _cobjk == 0 &&
                                     !mr->pic;
                    /* invokespecial 仍走原直呼/存根：<init> 与未初始化接收者不能走紧凑路径。 */
                    int compact_direct = (op == 0xb8u) && argc_cp >= 0 && mr;
                    if (compact_ok || compact_direct) {
                        fast_end = compact_ok
                            ? emit_compact_virt_site(&b, mr, (int)op, argc, pc,
                                                     op == 0xb9u ? pc + 5u : pc + 3u)
                            : emit_compact_direct_site(&b, mr, (int)op, argc, pc, pc + 3u);
                        const uint32_t used = b.len - site_start;
                        if ((site_budget && used > site_budget) ||
                            (method_cap && b.len > method_cap)) {
                            x64_rollback(&b, site_start, site_fix0, site_oom0);
                            fast_end = 0;
                            triv_done = hot_done = str_done = obj_done = (uint32_t)-1;
                        } else {
                            g_csit_stat_direct_sites++;
                        }
                    } else {
                    if (is_virt) {
                        int sfk = csit_string_fast_kind_cp(oname, mname, mdesc, argc, op);
                        if (sfk != SF_NONE) {
                            string_layout_export(vm, &g_csit_str_vsi, &g_csit_str_csi, &g_csit_str_hsi);
                            str_done = emit_string_fast_site(&b, sfk, argc);
                        } else {
                            int vff = csit_vfb_fast_kind_cp(oname, mname, mdesc, argc, op);
                            if (vff != VFF_NONE) str_done = emit_vfb_fast_site(&b, vff, argc);
                        }
                    }
                    const int objk = is_virt ? csit_object_fast_kind_cp(oname, mname, mdesc, argc) : 0;

                    emit_mov_ri64(&b, R_R11, (uint64_t)(uintptr_t)mr);
                    emit_cmp_mem_u8(&b, R_R11, OFF_CMR_STATE, 1);
                    slow_jcc(&b, &slow, CC_NE);
                    if (is_virt) {
                        /* 虚/单态接口调用：运行期单态守卫（recv → inst_class == ic_recv → ic_m/ic_decl） */
                        emit_cmp_mem_u8(&b, R_R11, OFF_CMR_KIND, op == 0xb9u ? 3 : 0);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_cmp_r_imm(&b, 0, R_R15, need);
                        slow_jcc(&b, &slow, CC_L);
                        /* 接收者槽 = stack[sp-1-argc] */
                        emit_mov_rr64(&b, R_RAX, R_R15);
                        emit_sub_imm(&b, 1, R_RAX, need);
                        emit_shl_imm(&b, 1, R_RAX, 4);
                        emit_alu_rr(&b, 1, 0x03u, R_RAX, R_R14);
                        emit_cmp_mem_u8(&b, R_RAX, 0, VAL_REF);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_load32(&b, R_RDX, R_RAX, 8);
                        emit_mov_rr32(&b, R_R8, R_RDX); /* 保存接收者句柄（身份哈希/相等用） */
                        emit_inline_heap_get_slow(&b, &slow); /* rax = Obj* */
                        emit_cmp_mem_u8(&b, R_RAX, OFF_OBJ_KIND, OBJ_INSTANCE);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_cmp_mem_u8(&b, R_RAX, OFF_OBJ_IS_FAKE, 0);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_mov_rr64(&b, R_R10, R_RAX); /* 保存接收者 Obj* 供 trivial getter 用 */
                        emit_load64(&b, R_R9, R_RAX, OFF_OBJ_INST_CLASS);
                        emit_test_rr(&b, 1, R_R9, R_R9);
                        slow_jcc(&b, &slow, CC_E);
                        emit_cmp_mem_u8(&b, R_R9, OFF_LC_IS_INET, 0);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_cmp_mem_i32(&b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
                        slow_jcc(&b, &slow, CC_NE);
                        if (objk) {
                            emit_load32(&b, R_RAX, R_R9,
                                        objk == 1 ? OFF_LC_HASH_IMPL : OFF_LC_EQUALS_IMPL);
                            emit_cmp_r_imm(&b, 0, R_RAX, 1);
                            uint32_t j_no = emit_jcc_placeholder(&b, CC_NE);
                            emit_stack_slot_addr(&b, R_RDX, -need);
                            if (objk == 1) {
                                emit_mov_rr32(&b, R_RCX, R_R8);
                                emit_add_imm(&b, 0, R_RCX, 1);
                                emit_store_u8_imm(&b, R_RDX, 0, VAL_INT);
                                emit_store32(&b, R_RDX, 8, R_RCX);
                            } else {
                                emit_load_u8(&b, R_RCX, R_RDX, 16);
                                emit_cmp_r_imm(&b, 0, R_RCX, VAL_REF);
                                uint32_t j_nr = emit_jcc_placeholder(&b, CC_NE);
                                emit_load32(&b, R_RCX, R_RDX, 24);
                                emit_alu_rr(&b, 0, 0x3Bu, R_RCX, R_R8);
                                emit_setcc(&b, CC_E, R_RCX);
                                emit_alu_ri32(&b, R_RCX, 0xff, 4);
                                uint32_t j_wr = emit_jmp_placeholder(&b);
                                bind_here(&b, j_nr);
                                emit_mov_ri32(&b, R_RCX, 0);
                                bind_here(&b, j_wr);
                                emit_store_u8_imm(&b, R_RDX, 0, VAL_INT);
                                emit_store32(&b, R_RDX, 8, R_RCX);
                                emit_sub_imm(&b, 0, R_R15, 1);
                            }
                            obj_done = emit_jmp_placeholder(&b);
                            bind_here(&b, j_no);
                        }
                        /* 单态 + 多态 PIC 选择目标：R8=MethodInfo*，R9=decl LoadedClass*
                           （R9 原为接收者 inst_class，匹配后复用为 decl） */
                        emit_mov_rr64(&b, R_R8, R_R9); /* R8 = receiver inst_class */
                        emit_load64(&b, R_RCX, R_R11, OFF_CMR_IC_RECV);
                        emit_alu_rr(&b, 1, 0x3Bu, R_RCX, R_R8);
                        uint32_t j_prim = emit_jcc_placeholder(&b, CC_E);
                        emit_load64(&b, R_RDX, R_R11, OFF_CMR_PIC);
                        emit_test_rr(&b, 1, R_RDX, R_RDX);
                        slow_jcc(&b, &slow, CC_E);
                        emit_mov_ri32(&b, R_RCX, 0);
                        uint32_t pic_loop = b.len;
                        emit_load64_sib(&b, R_RAX, R_RDX, R_RCX, 3);
                        emit_alu_rr(&b, 1, 0x3Bu, R_RAX, R_R8);
                        uint32_t j_pic_hit = emit_jcc_placeholder(&b, CC_E);
                        emit_add_imm(&b, 0, R_RCX, 1);
                        emit_cmp_r_imm(&b, 0, R_RCX, CP_PIC_EXTRA);
                        uint32_t j_pic_back = emit_jcc_placeholder(&b, CC_L);
                        patch_i32(&b, j_pic_back,
                                  (int32_t)((int64_t)pic_loop - ((int64_t)j_pic_back + 4)));
                        slow_jmp(&b, &slow);
                        bind_here(&b, j_pic_hit);
                        emit_lea64_sib(&b, R_RAX, R_RDX, R_RCX, 3, 0);
                        emit_load64(&b, R_R8, R_RAX, OFF_PIC_M);
                        emit_test_rr(&b, 1, R_R8, R_R8);
                        slow_jcc(&b, &slow, CC_E);
                        emit_load64(&b, R_R9, R_RAX, OFF_PIC_DECL);
                        emit_test_rr(&b, 1, R_R9, R_R9);
                        slow_jcc(&b, &slow, CC_E);
                        uint32_t j_pic_sel = emit_jmp_placeholder(&b);
                        bind_here(&b, j_prim);
                        emit_load64(&b, R_R8, R_R11, OFF_CMR_IC_M);
                        emit_test_rr(&b, 1, R_R8, R_R8);
                        slow_jcc(&b, &slow, CC_E);
                        emit_load64(&b, R_R9, R_R11, OFF_CMR_IC_DECL);
                        emit_test_rr(&b, 1, R_R9, R_R9);
                        slow_jcc(&b, &slow, CC_E);
                        uint32_t sel_done = b.len;
                        patch_i32(&b, j_pic_sel,
                                  (int32_t)((int64_t)sel_done - ((int64_t)j_pic_sel + 4)));
                        /* fast_tag 0（普通调用，允许进入 trivial 内联）/ 1 / 7 也可走直呼；
                           String 内建 fast_tag=1 的字符串接收者不是 OBJ_INSTANCE，会在上面守卫处落到存根。 */
                        emit_load_u8(&b, R_RCX, R_R11, OFF_CMR_FAST_TAG);
                        emit_cmp_r_imm(&b, 0, R_RCX, 0);
                        uint32_t j_ft0 = emit_jcc_placeholder(&b, CC_E);
                        emit_cmp_r_imm(&b, 0, R_RCX, 1);
                        uint32_t j_ft1 = emit_jcc_placeholder(&b, CC_E);
                        emit_cmp_r_imm(&b, 0, R_RCX, 7);
                        slow_jcc(&b, &slow, CC_NE);
                        /* fast_tag 0/1/7 对非字符串 OBJ_INSTANCE 接收者统一进入 trivial 内联判定 */
                        uint32_t ft0_off = b.len;
                        bind_here(&b, j_ft0);
                        patch_i32(&b, j_ft1, (int32_t)((int64_t)ft0_off - ((int64_t)j_ft1 + 4)));
                        if (want_triv) {
                            /* 只展开编译期目标的这一种 trivial_kind；目标变化则走存根 */
                            emit_mov_ri64(&b, R_RCX, (uint64_t)(uintptr_t)ctm);
                            emit_alu_rr(&b, 1, 0x3Bu, R_R8, R_RCX);
                            slow_jcc(&b, &slow, CC_NE);
                            triv_done = emit_trivial_single(&b, ct_kind, op, argc, need, &slow, ctm);
                        }
                        emit_loadzx16(&b, R_RAX, R_R8, OFF_MI_ACCESS);
                        emit_test_eax_imm32(&b, ACC_NATIVE | ACC_SYNCHRONIZED | ACC_ABSTRACT);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_load64(&b, R_RAX, R_R8, OFF_MI_CSIT_META);
                        emit_test_rr(&b, 1, R_RAX, R_RAX);
                        slow_jcc(&b, &slow, CC_E);
                        emit_cmp_mem_u8(&b, R_R8, OFF_MI_CSIT_STATE, 1);
                        slow_jcc(&b, &slow, CC_NE);
                        /* 接口默认方法的 ic_decl 是接口，其 init_state 可能一直是 NONE；
                           存根快路径同样不查声明类初始化，这里只在虚调用时保留守卫。 */
                        if (op != 0xb9u) {
                            emit_cmp_mem_i32(&b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
                            slow_jcc(&b, &slow, CC_NE);
                        }
                        emit_inline_push_frame(&b, argc, has_this, pc, &slow);
                    } else {
                        emit_cmp_mem_u8(&b, R_R11, OFF_CMR_KIND, op == 0xb8u ? 2 : 1);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_cmp_mem_u8(&b, R_R11, OFF_CMR_FAST_TAG, 0);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_load64(&b, R_R8, R_R11, OFF_CMR_M);
                        emit_test_rr(&b, 1, R_R8, R_R8);
                        slow_jcc(&b, &slow, CC_E);
                        emit_load64(&b, R_R9, R_R11, OFF_CMR_DECL);
                        emit_test_rr(&b, 1, R_R9, R_R9);
                        slow_jcc(&b, &slow, CC_E);
                        emit_cmp_mem_i32(&b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
                        slow_jcc(&b, &slow, CC_NE);
                        if (op == 0xb7u) {
                            /* invokespecial 需要检查接收者（<init> 时它必须是未初始化引用 => 走慢路径） */
                            emit_cmp_r_imm(&b, 0, R_R15, need);
                            slow_jcc(&b, &slow, CC_L);
                            emit_mov_rr64(&b, R_RAX, R_R15);
                            emit_sub_imm(&b, 1, R_RAX, need);
                            emit_shl_imm(&b, 1, R_RAX, 4);
                            emit_alu_rr(&b, 1, 0x03u, R_RAX, R_R14);
                            emit_cmp_mem_u8(&b, R_RAX, 0, VAL_REF);
                            slow_jcc(&b, &slow, CC_NE);
                        }
                        if (want_triv) {
                            emit_mov_ri64(&b, R_RCX, (uint64_t)(uintptr_t)ctm);
                            emit_alu_rr(&b, 1, 0x3Bu, R_R8, R_RCX);
                            slow_jcc(&b, &slow, CC_NE);
                            triv_done = emit_trivial_single(&b, ct_kind, op, argc, need, &slow, ctm);
                        }
                        emit_loadzx16(&b, R_RAX, R_R8, OFF_MI_ACCESS);
                        emit_test_eax_imm32(&b, ACC_NATIVE | ACC_SYNCHRONIZED | ACC_ABSTRACT);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_load64(&b, R_RAX, R_R8, OFF_MI_CSIT_META);
                        emit_test_rr(&b, 1, R_RAX, R_RAX);
                        slow_jcc(&b, &slow, CC_E);
                        emit_cmp_mem_u8(&b, R_R8, OFF_MI_CSIT_STATE, 1);
                        slow_jcc(&b, &slow, CC_NE);
                        emit_cmp_mem_i32(&b, R_R9, OFF_LC_INIT_STATE, CL_INIT_DONE);
                        slow_jcc(&b, &slow, CC_NE);
                        if (op == 0xb7u) {
                            /* 与存根一致：invokespecial 还要求常量池点名的类已初始化 */
                            emit_load64(&b, R_RAX, R_R11, OFF_CMR_LC);
                            emit_test_rr(&b, 1, R_RAX, R_RAX);
                            slow_jcc(&b, &slow, CC_E);
                            emit_cmp_mem_i32(&b, R_RAX, OFF_LC_INIT_STATE, CL_INIT_DONE);
                            slow_jcc(&b, &slow, CC_NE);
                        }
                        emit_inline_push_frame(&b, argc, has_this, pc, &slow);
                    }
                    fast_end = emit_native_call_and_resume(&b, pc, op == 0xb9u ? pc + 5u : pc + 3u);
                    uint32_t slow_off = b.len;
                    for (int si = 0; si < slow.n; si++) {
                        patch_i32(&b, slow.off[si],
                                  (int32_t)((int64_t)slow_off - ((int64_t)slow.off[si] + 4)));
                    }
                    const uint32_t used = b.len - site_start;
                    if ((site_budget && used > site_budget) ||
                        (method_budget && method_expand + used > method_budget)) {
                        /* 单站或本方法累计展开超预算：整段回滚，只保留轻量存根 */
                        x64_rollback(&b, site_start, site_fix0, site_oom0);
                        fast_end = 0;
                        triv_done = hot_done = str_done = obj_done = (uint32_t)-1;
                    } else {
                        method_expand += used;
                        g_csit_stat_direct_sites++;
                    }
                    }
                }
                emit_call_stay_helper(&b, fn, 1, (uint64_t)(uintptr_t)mr, 1, packed);
                if (direct && fast_end) {
                    patch_i32(&b, fast_end, (int32_t)((int64_t)b.len - ((int64_t)fast_end + 4)));
                }
                if (triv_done != (uint32_t)-1) {
                    patch_i32(&b, triv_done, (int32_t)((int64_t)b.len - ((int64_t)triv_done + 4)));
                }
                if (str_done != (uint32_t)-1) {
                    patch_i32(&b, str_done, (int32_t)((int64_t)b.len - ((int64_t)str_done + 4)));
                }
                if (obj_done != (uint32_t)-1) {
                    patch_i32(&b, obj_done, (int32_t)((int64_t)b.len - ((int64_t)obj_done + 4)));
                }
                if (hot_done != (uint32_t)-1) {
                    patch_i32(&b, hot_done, (int32_t)((int64_t)b.len - ((int64_t)hot_done + 4)));
                }
                break;
            }
            case 0xba: { /* invokedynamic */
                uint16_t idx = vm_u2(code + pc + 1u);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                emit_call_stay_helper(&b, (const void *)csit_rt_invokedynamic, 1, packed, 0, 0);
                break;
            }

            /* ===== 对象/数组创建 ===== */
            case 0xbb: { /* new：内联 bump-pointer + 实例槽 arena 分配，边界/未链接走 C 慢路径 */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpClassRes *cr = cp_class_slot(owner, idx);
                emit_inline_new_site(&b, cr, pc);
                break;
            }
            case 0xbc: { /* newarray：内联 bump-pointer 对象 + 元素缓冲分配/清零 */
                uint8_t atype = code[pc + 1u];
                emit_inline_newarray_site(&b, atype, pc);
                break;
            }
            case 0xbd: { /* anewarray */
                uint16_t idx = vm_u2(code + pc + 1u);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                emit_call_stay_helper(&b, (const void *)csit_rt_anewarray, 1, packed, 0, 0);
                break;
            }
            case 0xbe: { /* arraylength */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc); /* rax = Obj* */
                emit_load_u8(&b, R_RCX, R_RAX, OFF_OBJ_KIND);
                emit_sub_imm(&b, 0, R_RCX, OBJ_INT_ARRAY);
                emit_cmp_r_imm(&b, 0, R_RCX, 8); /* OBJ_INT_ARRAY..OBJ_REF_ARRAY 连续 */
                emit_jcc_deopt(&b, CC_A, pc);
                emit_load32(&b, R_RAX, R_RAX, OFF_OBJ_LENGTH);
                emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                emit_store32(&b, R_R8, 8, R_RAX);
                break;
            }

            /* ===== 类型检查 ===== */
            case 0xc0: case 0xc1: { /* checkcast / instanceof */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpClassRes *cr = cp_class_slot(owner, idx);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                const void *fn = op == 0xc0u ? (const void *)csit_rt_checkcast
                                             : (const void *)csit_rt_instanceof;
                /* 单态 IC 快路径内联：普通 OBJ_INSTANCE 接收者 + 已缓存 (recv class → 结果)
                   直接判定，不再每次 setjmp C 辅助函数；null / 非普通实例 / IC miss 走慢路径。 */
                CsitSlowJmps tslow; memset(&tslow, 0, sizeof(tslow));
                uint32_t tdone[6]; int ntd = 0;
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                emit_load_u8(&b, R_RAX, R_R8, 0);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_NULL);
                uint32_t j_null = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_REF);
                slow_jcc(&b, &tslow, CC_NE);
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get_slow(&b, &tslow);
                emit_cmp_mem_u8(&b, R_RAX, OFF_OBJ_KIND, OBJ_INSTANCE);
                slow_jcc(&b, &tslow, CC_NE);
                emit_mov_ri64(&b, R_R10, (uint64_t)(uintptr_t)cr);
                emit_cmp_mem_u8(&b, R_R10, OFF_CR_SUB_READY, 0);
                slow_jcc(&b, &tslow, CC_E);
                emit_load64(&b, R_RCX, R_RAX, OFF_OBJ_INST_CLASS);
                emit_load64(&b, R_RDX, R_R10, OFF_CR_SUB_RECV);
                emit_alu_rr(&b, 1, 0x3Bu, R_RCX, R_RDX);
                slow_jcc(&b, &tslow, CC_NE);
                emit_load_u8(&b, R_RCX, R_R10, OFF_CR_SUB_RESULT);
                if (op == 0xc0u) {
                    emit_cmp_r_imm(&b, 0, R_RCX, 0);
                    slow_jcc(&b, &tslow, CC_E);
                    tdone[ntd++] = emit_jmp_placeholder(&b);
                } else {
                    emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                    emit_store32(&b, R_R8, 8, R_RCX);
                    tdone[ntd++] = emit_jmp_placeholder(&b);
                }
                uint32_t null_off = b.len;
                patch_i32(&b, j_null, (int32_t)((int64_t)null_off - ((int64_t)j_null + 4)));
                if (op == 0xc1u) {
                    emit_mov_ri32(&b, R_RCX, 0);
                    emit_store_u8_imm(&b, R_R8, 0, VAL_INT);
                    emit_store32(&b, R_R8, 8, R_RCX);
                }
                tdone[ntd++] = emit_jmp_placeholder(&b);
                uint32_t tslow_off = b.len;
                for (int si = 0; si < tslow.n; si++)
                    patch_i32(&b, tslow.off[si], (int32_t)((int64_t)tslow_off - ((int64_t)tslow.off[si] + 4)));
                emit_call_stay_helper(&b, fn, 1, (uint64_t)(uintptr_t)cr, 1, packed);
                uint32_t tdone_off = b.len;
                for (int di = 0; di < ntd; di++)
                    patch_i32(&b, tdone[di], (int32_t)((int64_t)tdone_off - ((int64_t)tdone[di] + 4)));
                break;
            }

            /* ===== 同步（单线程可重入计数，与 monitor_enter_ref/exit_ref 语义一致） ===== */
            case 0xc2: case 0xc3: { /* monitorenter / monitorexit */
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_R8, -1);
                /* 非 VAL_REF（含 VAL_NULL）交给解释器抛 NPE / 报错 */
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc); /* rax = Obj* */
                if (op == 0xc2u) {
                    emit_load32(&b, R_RCX, R_RAX, OFF_OBJ_MONITOR_CNT);
                    emit_add_imm(&b, 0, R_RCX, 1);
                    emit_store32(&b, R_RAX, OFF_OBJ_MONITOR_CNT, R_RCX);
                } else {
                    emit_load32(&b, R_RCX, R_RAX, OFF_OBJ_MONITOR_CNT);
                    emit_cmp_r_imm(&b, 0, R_RCX, 1);
                    emit_jcc_deopt(&b, CC_L, pc); /* count <= 0：解释器报错 */
                    emit_sub_imm(&b, 0, R_RCX, 1);
                    emit_store32(&b, R_RAX, OFF_OBJ_MONITOR_CNT, R_RCX);
                }
                emit_sub_imm(&b, 0, R_R15, 1);
                break;
            }

            default: /* athrow/wide/multianewarray/未实现指令：解释器单步 */
                emit_deopt_at(&b, pc);
                break;
        }
        pc += ilen;
    }

    /* ===== 统一尾声、共享出口桩与回填 ===== */
    if (!b.oom) {
        /* 回填 switch 跳转表：表项为相对表基址的 int32 原生代码偏移。 */
        for (int ti = 0; ti < nswtabs && !b.oom; ti++) {
            CsitSwitchTab *tab = &swtabs[ti];
            for (uint32_t i = 0; i < tab->count; i++) {
                uint32_t tpc = tab->target_pcs[i];
                if (tpc >= bc_len || cm->entry_off[tpc] == 0) { b.oom = 1; break; }
                int32_t rel = (int32_t)((int64_t)cm->entry_off[tpc] - (int64_t)tab->table_off);
                patch_i32(&b, tab->slot_base + i * tab->stride, rel);
            }
        }
    }
    if (!b.oom) {
        /* 方法级共享 stay-helper 调用桩：rax=fn, r8/r9 已由站点备好 */
        uint32_t stay_stub_off = 0;
        int need_stay_stub = 0;
        for (uint32_t fi = 0; fi < b.fix_n; fi++)
            if (b.fixups[fi].kind == FIX_STAY_STUB) { need_stay_stub = 1; break; }
        if (need_stay_stub) {
            stay_stub_off = b.len;
            emit_store32(&b, R_R12, OFF_FRAME_SP, R_R15);
            emit_mov_rr64(&b, R_RCX, R_RBX); /* vm */
            emit_mov_rr64(&b, R_RDX, R_R12); /* f */
            emit_sub_imm(&b, 1, R_RSP, 8); /* 对齐 C ABI 栈（站点 call 又压了 8 字节） */
            emit_call_reg(&b, R_RAX);
            emit_add_imm(&b, 1, R_RSP, 8);
            emit_test_rr(&b, 0, R_RAX, R_RAX);
            uint32_t stay_ok = emit_jcc_placeholder(&b, CC_E);
            /* 非零退出：丢弃 call 压入的返回地址后跳统一尾声（返回码在 eax） */
            emit_add_imm(&b, 1, R_RSP, 8);
            emit_jmp_fix(&b, FIX_EPILOGUE, 0);
            bind_here(&b, stay_ok);
            emit_load32_sxd(&b, R_R15, R_R12, OFF_FRAME_SP);
            emit_u8(&b, 0xC3u); /* ret */
        }
        uint32_t epilogue_off = b.len;
        emit_add_imm(&b, 1, R_RSP, 40);
        emit_pop(&b, R_R15);
        emit_pop(&b, R_R14);
        emit_pop(&b, R_R13);
        emit_pop(&b, R_R12);
        emit_pop(&b, R_RDI);
        emit_pop(&b, R_RSI);
        emit_pop(&b, R_RBX);
        emit_pop(&b, R_RBP);
        emit_u8(&b, 0xC3u); /* ret */

        uint32_t deopt_off = b.len;
        emit_store32(&b, R_R12, OFF_FRAME_SP, R_R15);
        emit_store32(&b, R_R12, OFF_FRAME_PC, R_RCX);
        /* 统计关闭时辅助函数立即返回；rdx=reason，rcx=f */
        emit_mov_rr64(&b, R_RCX, R_R12);
        emit_mov_ri64(&b, R_RAX, (uint64_t)(uintptr_t)csit_rt_note_deopt);
        emit_call_reg(&b, R_RAX);
        emit_mov_ri32(&b, R_RAX, CSIT_RET_DEOPT);
        uint32_t d_jmp = emit_jmp_placeholder(&b);
        patch_i32(&b, d_jmp, (int32_t)((int64_t)epilogue_off - ((int64_t)d_jmp + 4)));

        uint32_t cont_off = b.len;
        emit_store32(&b, R_R12, OFF_FRAME_SP, R_R15);
        emit_store32(&b, R_R12, OFF_FRAME_PC, R_RCX);
        emit_mov_ri32(&b, R_RAX, CSIT_RET_CONT);
        uint32_t c_jmp = emit_jmp_placeholder(&b);
        patch_i32(&b, c_jmp, (int32_t)((int64_t)epilogue_off - ((int64_t)c_jmp + 4)));

        for (uint32_t fi = 0; fi < b.fix_n && !b.oom; fi++) {
            X64Fixup *fx = &b.fixups[fi];
            uint32_t target_off = 0;
            if (fx->kind == FIX_BC_PC) {
                if (fx->target_id >= bc_len) { b.oom = 1; break; }
                target_off = cm->entry_off[fx->target_id];
                if (target_off == 0) { b.oom = 1; break; }
            } else if (fx->kind == FIX_EPILOGUE) {
                target_off = epilogue_off;
            } else if (fx->kind == FIX_DEOPT) {
                target_off = deopt_off;
            } else if (fx->kind == FIX_STAY_STUB) {
                target_off = stay_stub_off;
            } else {
                target_off = cont_off;
            }
            int32_t rel = (int32_t)((int64_t)target_off - ((int64_t)fx->patch_off + 4));
            patch_i32(&b, fx->patch_off, rel);
        }
    }

    if (b.oom || !b.data || b.len == 0) {
        csit_switch_tab_free(swtabs, nswtabs);
        x64_free(&b);
        free(cm);
        free(bstart);
        free(bhard);
        free(valid_pc);
        free(sdepth);
        vm_typemap_free(&tmap);
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }

    void *exec = csit_alloc_exec(b.len);
    if (!exec) {
        csit_switch_tab_free(swtabs, nswtabs);
        x64_free(&b);
        free(cm);
        free(bstart);
        free(bhard);
        free(valid_pc);
        free(sdepth);
        vm_typemap_free(&tmap);
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }
    uint32_t native_len = b.len;
    memcpy(exec, b.data, native_len);
    csit_switch_tab_free(swtabs, nswtabs);
    x64_free(&b);
    free(bstart);
    free(bhard);
    free(valid_pc);
    free(sdepth);
    vm_typemap_free(&tmap);

    cm->fn = (CsitEntryFn)exec;
    cm->code_base = (const uint8_t *)exec;
    cm->native_len = native_len;
    m->csit_meta = cm;
    m->csit_state = 1;
    if (getenv("CSG_PROF_PC") && getenv("CSG_PROF_PC_OUT")) {
        static FILE *jit_fp = NULL;
        static int jit_map_n = 0;
        if (!jit_fp) {
            char jmpath[640];
            snprintf(jmpath, sizeof(jmpath), "%s.jit", getenv("CSG_PROF_PC_OUT"));
            jit_fp = fopen(jmpath, "w");
            if (jit_fp) setvbuf(jit_fp, NULL, _IOFBF, 1u << 20);
        }
        if (jit_fp) {
            const char *mn = cf_utf8(&owner->cf, m->name_index);
            const char *md = cf_utf8(&owner->cf, m->desc_index);
            fprintf(jit_fp, "0x%llx 0x%llx %s.%s%s\n",
                    (unsigned long long)(uintptr_t)exec, (unsigned long long)native_len,
                    owner->name ? owner->name : "?", mn ? mn : "?", md ? md : "");
            if ((++jit_map_n & 255) == 0) fflush(jit_fp);
        }
    }
    csit_stat_compiled(bc_len, native_len);
    return 0;
}

/* 计时包装：只在首次真正尝试编译（csit_state == 0）时统计，重复进入不重复计。 */
int csit_compile_method(Vm *vm, LoadedClass *owner, MethodInfo *m) {
    if (!owner || !m || m->csit_state != 0)
        return csit_compile_method_impl(vm, owner, m);
    double t0 = csit_now_ms();
    int r = csit_compile_method_impl(vm, owner, m);
    csit_stat_compile_attempt(csit_now_ms() - t0);
    return r;
}
#endif
