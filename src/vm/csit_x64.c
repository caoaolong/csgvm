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

#define OFF_VM_HEAP_BLOCKS      ((int32_t)offsetof(Vm, heap_blocks))
#define OFF_VM_HEAP_BLOCK_COUNT ((int32_t)offsetof(Vm, heap_block_count))
#define OFF_VM_HEAP_COUNT       ((int32_t)offsetof(Vm, heap_count))

#define OFF_OBJ_KIND        ((int32_t)offsetof(Obj, kind))
#define OFF_OBJ_IS_FAKE     ((int32_t)offsetof(Obj, is_fake))
#define OFF_OBJ_LENGTH      ((int32_t)offsetof(Obj, length))
#define OFF_OBJ_INTS        ((int32_t)offsetof(Obj, ints))
#define OFF_OBJ_LONGS       ((int32_t)offsetof(Obj, longs))
#define OFF_OBJ_FLOATS      ((int32_t)offsetof(Obj, floats))
#define OFF_OBJ_DOUBLES     ((int32_t)offsetof(Obj, doubles))
#define OFF_OBJ_REFS        ((int32_t)offsetof(Obj, refs))
#define OFF_OBJ_INST_CLASS  ((int32_t)offsetof(Obj, inst_class))
#define OFF_OBJ_SLOT_COUNT  ((int32_t)offsetof(Obj, slot_count))
#define OFF_OBJ_MONITOR_CNT ((int32_t)offsetof(Obj, monitor_count))
#define OFF_OBJ_SLOTS       ((int32_t)offsetof(Obj, slots))

#define OFF_LC_INIT_STATE   ((int32_t)offsetof(LoadedClass, init_state))
#define OFF_LC_STATICS      ((int32_t)offsetof(LoadedClass, statics))

#define OFF_FR_STATE        ((int32_t)offsetof(CpFieldRes, state))
#define OFF_FR_IS_STATIC    ((int32_t)offsetof(CpFieldRes, is_static))
#define OFF_FR_KIND         ((int32_t)offsetof(CpFieldRes, kind))
#define OFF_FR_SLOT         ((int32_t)offsetof(CpFieldRes, slot))
#define OFF_FR_DECL         ((int32_t)offsetof(CpFieldRes, decl))

#define OFF_CR_LDC_HANDLE   ((int32_t)offsetof(CpClassRes, ldc_handle))
#define OFF_CR_LDC_READY    ((int32_t)offsetof(CpClassRes, ldc_ready))
#define OFF_CR_SUB_RECV     ((int32_t)offsetof(CpClassRes, sub_recv))
#define OFF_CR_SUB_READY    ((int32_t)offsetof(CpClassRes, sub_ready))
#define OFF_CR_SUB_RESULT   ((int32_t)offsetof(CpClassRes, sub_result))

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
    FIX_CONT_PC   = 3  /* 跳向共享抢占让步出口（ecx = target_pc） */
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

static inline void emit_shr_imm32(X64Buf *b, int dst, uint8_t shift) {
    emit_rex(b, 0, 0, 0, dst, 0);
    emit_u8(b, 0xC1u);
    emit_modrm_rr(b, 5, dst);
    emit_u8(b, shift);
}

/* 通用 reg op= rm（add=0x03, or=0x0B, and=0x23, sub=0x2B, xor=0x33, cmp=0x3B） */
static inline void emit_alu_rr(X64Buf *b, int w64, uint8_t op_reg_rm, int dst, int src) {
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

/* 跳转到当前指令 pc 的回退解释点：mov ecx, pc; jmp L_deopt */
static void emit_deopt_at(X64Buf *b, uint32_t pc) {
    emit_mov_ri32(b, R_RCX, (int32_t)pc);
    emit_jmp_fix(b, FIX_DEOPT, 0);
}

/* 当条件 cc 成立时跳去当前 pc 的解释器回退分支 */
static void emit_jcc_deopt(X64Buf *b, uint8_t cc, uint32_t pc) {
    uint32_t skip = emit_jcc_placeholder(b, (uint8_t)(cc ^ 1u));
    emit_deopt_at(b, pc);
    bind_here(b, skip);
}

/* 计算 &f->stack[sp] 到 rax（不改变 r15） */
static void emit_stack_slot_addr(X64Buf *b, int dst_reg, int32_t slot_delta) {
    emit_mov_rr64(b, dst_reg, R_R15);
    emit_shl_imm(b, 1, dst_reg, 4);
    emit_alu_rr(b, 1, 0x03u, dst_reg, R_R14); /* add dst, r14 */
    if (slot_delta != 0) emit_add_imm(b, 1, dst_reg, slot_delta * 16);
}

/* 检查 sp >= need_pop */
static void emit_check_pop(X64Buf *b, int32_t need_pop, uint32_t pc) {
    emit_rex(b, 0, 0, 0, R_R15, 0);
    emit_u8(b, 0x83u);
    emit_modrm_rr(b, 7, R_R15); /* cmp r15d, imm8 */
    emit_u8(b, (uint8_t)need_pop);
    emit_jcc_deopt(b, CC_L, pc);
}

/* 检查 sp + need_push <= stack_cap (edi) */
static void emit_check_push1(X64Buf *b, uint32_t pc) {
    emit_alu_rr(b, 0, 0x3Bu, R_R15, R_RDI); /* cmp r15d, edi */
    emit_jcc_deopt(b, CC_GE, pc);
}

static void emit_check_push2(X64Buf *b, uint32_t pc) {
    emit_mov_rr32(b, R_RAX, R_R15);
    emit_add_imm(b, 0, R_RAX, 2);
    emit_alu_rr(b, 0, 0x3Bu, R_RAX, R_RDI); /* cmp eax, edi */
    emit_jcc_deopt(b, CC_G, pc);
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

/* 内联 heap_get(vm, edx)：成功将有效 Obj* 放入 rax，失败跳 deopt(pc)。破坏 rax, rcx, rdx。 */
static void emit_inline_heap_get(X64Buf *b, uint32_t pc) {
    emit_test_rr(b, 0, R_RDX, R_RDX);
    emit_jcc_deopt(b, CC_S, pc); /* edx < 0 */
    emit_cmp_mem_r32(b, R_RDX, R_RBX, OFF_VM_HEAP_COUNT);
    emit_jcc_deopt(b, CC_GE, pc); /* edx >= vm->heap_count */

    emit_mov_rr32(b, R_RCX, R_RDX);
    emit_shr_imm32(b, R_RCX, 16); /* ecx = block */
    emit_cmp_mem_r32(b, R_RCX, R_RBX, OFF_VM_HEAP_BLOCK_COUNT);
    emit_jcc_deopt(b, CC_GE, pc);

    emit_load64(b, R_RAX, R_RBX, OFF_VM_HEAP_BLOCKS);
    /* mov rax, [rax + rcx*8] */
    emit_rex(b, 1, R_RAX, R_RCX, R_RAX, 0);
    emit_u8(b, 0x8Bu);
    emit_modrm_sib(b, R_RAX, R_RAX, R_RCX, 3, 0);
    emit_test_rr(b, 1, R_RAX, R_RAX);
    emit_jcc_deopt(b, CC_E, pc);

    /* movzx edx, dx -> 0F B7 D2 */
    emit_u8(b, 0x0Fu); emit_u8(b, 0xB7u); emit_u8(b, 0xD2u);
    /* imul rdx, rdx, sizeof(Obj) */
    emit_rex(b, 1, R_RDX, 0, R_RDX, 0);
    emit_u8(b, 0x69u);
    emit_modrm_rr(b, R_RDX, R_RDX);
    emit_u32(b, (uint32_t)sizeof(Obj));

    emit_alu_rr(b, 1, 0x03u, R_RAX, R_RDX); /* add rax, rdx */
    emit_cmp_mem_u8(b, R_RAX, OFF_OBJ_KIND, OBJ_FREE);
    emit_jcc_deopt(b, CC_E, pc);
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

/* 栈槽 kind 必须等于 want，否则回退解释器 */
static inline void emit_expect_kind(X64Buf *b, int base, int32_t disp,
                                    uint8_t want, uint32_t pc) {
    emit_cmp_mem_u8(b, base, disp, want);
    emit_jcc_deopt(b, CC_NE, pc);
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

/* 同步 sp 并调用返回 CSIT_STAY(0) / 非0退出码 的 4 参数以内 MS ABI C 辅助函数 */
static void emit_call_stay_helper(X64Buf *b, const void *fn_ptr,
                                  int has_r8, uint64_t r8_imm,
                                  int has_r9, uint64_t r9_imm) {
    emit_store32(b, R_R12, OFF_FRAME_SP, R_R15);
    emit_mov_rr64(b, R_RCX, R_RBX); /* vm */
    emit_mov_rr64(b, R_RDX, R_R12); /* f */
    if (has_r8) emit_mov_ri64(b, R_R8, r8_imm);
    if (has_r9) emit_mov_ri64(b, R_R9, r9_imm);
    emit_mov_ri64(b, R_RAX, (uint64_t)(uintptr_t)fn_ptr);
    emit_call_reg(b, R_RAX);
    emit_test_rr(b, 0, R_RAX, R_RAX);
    emit_jcc_fix(b, CC_NE, FIX_EPILOGUE, 0);
    emit_load32_sxd(b, R_R15, R_R12, OFF_FRAME_SP);
}

/* 计算单条字节码长度；非法/截断返回 0 */
static uint32_t bc_insn_len(const uint8_t *code, uint32_t len, uint32_t pc) {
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

    CsitMethod *cm = (CsitMethod *)calloc(1, sizeof(CsitMethod) + bc_len * sizeof(uint32_t));
    if (!cm) {
        free(valid_pc);
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }
    cm->bc_len = bc_len;

    X64Buf b;
    x64_init(&b, bc_len * 20u + 256u);

    /* ===== 发射统一序言（Prologue） =====
     * 入参：rcx=vm, rdx=f, r8=resume_rip, r9d=preempt_on */
    emit_push(&b, R_RBP);
    emit_mov_rr64(&b, R_RBP, R_RSP);
    emit_push(&b, R_RBX);
    emit_push(&b, R_RSI);
    emit_push(&b, R_RDI);
    emit_push(&b, R_R12);
    emit_push(&b, R_R13);
    emit_push(&b, R_R14);
    emit_push(&b, R_R15);
    emit_sub_imm(&b, 1, R_RSP, 40); /* 7*8 + 40 = 96 (16B 对齐 + 32B MS shadow space) */

    emit_mov_rr64(&b, R_RBX, R_RCX);                  /* rbx = vm */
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
                emit_cmp_mem_u8(&b, R_R13, (int32_t)slot * 16, VAL_FLOAT);
                emit_jcc_deopt(&b, CC_NE, pc);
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
                emit_cmp_mem_u8(&b, R_R13, (int32_t)slot * 16, want_k);
                emit_jcc_deopt(&b, CC_NE, pc);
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
                emit_sub_imm(&b, 0, R_R15, 1);
                emit_stack_slot_addr(&b, R_RAX, 0);
                emit_load_v128(&b, 0, R_RAX, 0);
                emit_store_v128(&b, R_R13, (int32_t)slot * 16, 0);
                break;
            }
            case 0x38: case 0x43: case 0x44: case 0x45: case 0x46: { /* fstore */
                uint16_t slot = (op == 0x38u) ? (uint16_t)code[pc + 1u] : (uint16_t)(op - 0x43u);
                if (slot >= m->max_locals) { emit_deopt_at(&b, pc); break; }
                emit_check_pop(&b, 1, pc);
                emit_stack_slot_addr(&b, R_RAX, -1);
                emit_cmp_mem_u8(&b, R_RAX, 0, VAL_FLOAT);
                emit_jcc_deopt(&b, CC_NE, pc);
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
                emit_cmp_mem_u8(&b, R_RAX, 16, VAL_TOP);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_cmp_mem_u8(&b, R_RAX, 0, want_k);
                emit_jcc_deopt(&b, CC_NE, pc);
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
                emit_deopt_at(&b, pc); /* 非法键/入口缺失：单步解释器 */
                bind_here(&b, sw_ok);
                emit_load32_sxd(&b, R_R15, R_R12, OFF_FRAME_SP);
                emit_jmp_reg(&b, R_RAX);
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
            case 0xb1: /* return */
                emit_call_exit_helper(&b, (const void *)csit_rt_return_void, 0, 0);
                break;
            case 0xac: case 0xae: case 0xb0: /* ireturn / freturn / areturn */
                emit_call_exit_helper(&b, (const void *)csit_rt_return_val, 1, (uint64_t)op);
                break;
            case 0xad: /* lreturn */
                emit_call_exit_helper(&b, (const void *)csit_rt_return_long, 0, 0);
                break;
            case 0xaf: /* dreturn */
                emit_call_exit_helper(&b, (const void *)csit_rt_return_double, 0, 0);
                break;

            /* ===== 字段访问（内联快路径，条件不满足时回退解释器） ===== */
            case 0xb2: { /* getstatic */
                uint16_t idx = vm_u2(code + pc + 1u);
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
                CpFieldRes *fr = cp_field_slot(owner, idx);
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
                CpFieldRes *fr = cp_field_slot(owner, idx);
                if (!fr) { emit_deopt_at(&b, pc); break; }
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
                emit_shl_imm(&b, 1, R_RDX, 4);
                emit_alu_rr(&b, 1, 0x03u, R_RCX, R_RDX); /* rcx = &slots[slot] */
                emit_load_u8(&b, R_RAX, R_RCX, 0); /* sv->kind */
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_LONG);
                uint32_t gf_long = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_DOUBLE);
                uint32_t gf_dbl = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_FLOAT);
                uint32_t gf_s1 = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RAX, VAL_NULL);
                uint32_t gf_s2 = emit_jcc_placeholder(&b, CC_BE);
                emit_deopt_at(&b, pc);
                bind_here(&b, gf_s1);
                bind_here(&b, gf_s2);
                emit_store_u8_reg(&b, R_R8, 0, R_RAX);
                emit_load32(&b, R_RDX, R_RCX, 8);
                emit_store32(&b, R_R8, 8, R_RDX);
                uint32_t gf_done = emit_jmp_placeholder(&b);
                bind_here(&b, gf_long);
                bind_here(&b, gf_dbl);
                emit_store_u8_reg(&b, R_R8, 0, R_RAX);
                emit_load64(&b, R_RDX, R_RCX, 8);
                emit_store64(&b, R_R8, 8, R_RDX);
                emit_store_u8_imm(&b, R_R8, 16, VAL_TOP);
                emit_store32_imm(&b, R_R8, 24, 0);
                emit_add_imm(&b, 0, R_R15, 1);
                bind_here(&b, gf_done);
                break;
            }
            case 0xb5: { /* putfield */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpFieldRes *fr = cp_field_slot(owner, idx);
                if (!fr) { emit_deopt_at(&b, pc); break; }
                emit_mov_ri64(&b, R_R9, (uint64_t)(uintptr_t)fr);
                emit_cmp_mem_u8(&b, R_R9, OFF_FR_STATE, 1);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_cmp_mem_u8(&b, R_R9, OFF_FR_IS_STATIC, 0);
                emit_jcc_deopt(&b, CC_NE, pc);
                emit_load_u8(&b, R_RAX, R_R9, OFF_FR_KIND);
                emit_cmp_r_imm(&b, 0, R_RAX, 'J');
                uint32_t pf_long = emit_jcc_placeholder(&b, CC_E);
                emit_cmp_r_imm(&b, 0, R_RAX, 'D');
                uint32_t pf_dbl = emit_jcc_placeholder(&b, CC_E);
                /* 单槽 */
                emit_check_pop(&b, 2, pc);
                emit_stack_slot_addr(&b, R_R8, -2);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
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
                emit_shl_imm(&b, 1, R_RDX, 4);
                emit_alu_rr(&b, 1, 0x03u, R_RCX, R_RDX);
                emit_load_u8(&b, R_RAX, R_R8, 16);
                emit_store_u8_reg(&b, R_RCX, 0, R_RAX);
                emit_load32(&b, R_RAX, R_R8, 24);
                emit_store32(&b, R_RCX, 8, R_RAX);
                emit_sub_imm(&b, 0, R_R15, 2);
                uint32_t pf_done = emit_jmp_placeholder(&b);
                /* 宽槽 */
                bind_here(&b, pf_long);
                bind_here(&b, pf_dbl);
                emit_check_pop(&b, 3, pc);
                emit_stack_slot_addr(&b, R_R8, -3);
                emit_expect_kind(&b, R_R8, 0, VAL_REF, pc);
                emit_expect_kind(&b, R_R8, 32, VAL_TOP, pc);
                emit_cmp_r_imm(&b, 0, R_RAX, 'J');
                uint32_t pf_w_dbl = emit_jcc_placeholder(&b, CC_NE);
                emit_expect_kind(&b, R_R8, 16, VAL_LONG, pc);
                emit_mov_ri32(&b, R_R10, VAL_LONG);
                uint32_t pf_w_join = emit_jmp_placeholder(&b);
                bind_here(&b, pf_w_dbl);
                emit_expect_kind(&b, R_R8, 16, VAL_DOUBLE, pc);
                emit_mov_ri32(&b, R_R10, VAL_DOUBLE);
                bind_here(&b, pf_w_join);
                emit_load32(&b, R_RDX, R_R8, 8);
                emit_inline_heap_get(&b, pc);
                emit_load32_sxd(&b, R_RDX, R_R9, OFF_FR_SLOT);
                emit_test_rr(&b, 1, R_RDX, R_RDX);
                emit_jcc_deopt(&b, CC_S, pc);
                emit_lea_r32_disp(&b, R_R11, R_RDX, 1);
                emit_cmp_mem_r32(&b, R_R11, R_RAX, OFF_OBJ_SLOT_COUNT);
                emit_jcc_deopt(&b, CC_GE, pc); /* slot+1 必须 < slot_count */
                emit_load64(&b, R_RCX, R_RAX, OFF_OBJ_SLOTS);
                emit_test_rr(&b, 1, R_RCX, R_RCX);
                emit_jcc_deopt(&b, CC_E, pc);
                emit_shl_imm(&b, 1, R_RDX, 4);
                emit_alu_rr(&b, 1, 0x03u, R_RCX, R_RDX);
                emit_store_u8_reg(&b, R_RCX, 0, R_R10);
                emit_load64(&b, R_RAX, R_R8, 24);
                emit_store64(&b, R_RCX, 8, R_RAX);
                emit_store_u8_imm(&b, R_RCX, 16, VAL_TOP);
                emit_store32_imm(&b, R_RCX, 24, 0);
                emit_sub_imm(&b, 0, R_R15, 3);
                bind_here(&b, pf_done);
                break;
            }

            /* ===== 方法调用 ===== */
            case 0xb6: case 0xb7: case 0xb8: {
                uint16_t idx = vm_u2(code + pc + 1u);
                CpMethodRes *mr = cp_method_slot(owner, idx);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                const void *fn = op == 0xb6u ? (const void *)csit_rt_invokevirtual
                                : op == 0xb7u ? (const void *)csit_rt_invokespecial
                                              : (const void *)csit_rt_invokestatic;
                emit_call_stay_helper(&b, fn, 1, (uint64_t)(uintptr_t)mr, 1, packed);
                break;
            }
            case 0xb9: { /* invokeinterface */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpMethodRes *mr = cp_method_slot(owner, idx);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                emit_call_stay_helper(&b, (const void *)csit_rt_invokeinterface,
                                      1, (uint64_t)(uintptr_t)mr, 1, packed);
                break;
            }
            case 0xba: { /* invokedynamic */
                uint16_t idx = vm_u2(code + pc + 1u);
                uint64_t packed = ((uint64_t)pc << 16) | (uint64_t)idx;
                emit_call_stay_helper(&b, (const void *)csit_rt_invokedynamic, 1, packed, 0, 0);
                break;
            }

            /* ===== 对象/数组创建 ===== */
            case 0xbb: { /* new */
                uint16_t idx = vm_u2(code + pc + 1u);
                CpClassRes *cr = cp_class_slot(owner, idx);
                uint64_t packed = (uint64_t)pc << 16;
                emit_call_stay_helper(&b, (const void *)csit_rt_new,
                                      1, (uint64_t)(uintptr_t)cr, 1, packed);
                break;
            }
            case 0xbc: { /* newarray */
                uint8_t atype = code[pc + 1u];
                emit_call_stay_helper(&b, (const void *)csit_rt_newarray,
                                      1, (uint64_t)atype, 1, (uint64_t)pc);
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
                emit_call_stay_helper(&b, fn, 1, (uint64_t)(uintptr_t)cr, 1, packed);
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
            } else {
                target_off = cont_off;
            }
            int32_t rel = (int32_t)((int64_t)target_off - ((int64_t)fx->patch_off + 4));
            patch_i32(&b, fx->patch_off, rel);
        }
    }

    if (b.oom || !b.data || b.len == 0) {
        x64_free(&b);
        free(cm);
        free(valid_pc);
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }

    void *exec = csit_alloc_exec(b.len);
    if (!exec) {
        x64_free(&b);
        free(cm);
        free(valid_pc);
        m->csit_state = -1;
        csit_stat_skipped();
        return -1;
    }
    uint32_t native_len = b.len;
    memcpy(exec, b.data, native_len);
    x64_free(&b);
    free(valid_pc);

    cm->fn = (CsitEntryFn)exec;
    cm->code_base = (const uint8_t *)exec;
    cm->native_len = native_len;
    m->csit_meta = cm;
    m->csit_state = 1;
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
