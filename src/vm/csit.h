#ifndef CSIT_H
#define CSIT_H

#include "vm_internal.h"

/* CSIT（CSG Just-In-Time）模块：面向 x86_64 的轻量基线即时编译器
 *
 * 统一正交状态码（同时用于 CsitEntryFn 返回值与 C Helper 返回值）：
 * - CSIT_STAY      (0)：仅用于 C Helper 返回给机器码：已在当前帧原地完成，重载 sp 后继续执行下一条机器码。
 * - CSIT_RET_CONT  (1)：栈帧已切换（压入子调用帧、当前帧 return 弹出、异常已投递或抢占让步），
 *                       exec_loop 直接 continue 进入下一轮循环。
 * - CSIT_RET_DONE  (2)：根栈帧（frame_count == 1）正常 return，整个 execute() 完成并返回 0。
 * - CSIT_RET_DEOPT (3)：当前字节码需回退解释器单步处理（未解析常量池、冷门指令或边界异常），
 *                       f->pc 与 f->sp 已精确写回，exec_loop 紧接着执行下方 switch(op)。
 * - CSIT_RET_RET   (4)：当前帧已在机器码内联退帧（vm->frame_count 已减一，返回值已压入调用者栈），
 *                       调用方若是机器码直呼点则原地继续执行，否则交回调度层继续下一轮循环。
 * - CSIT_RET_ERR  (-1)：不可恢复的虚拟机运行期错误。
 */
enum {
    CSIT_RET_ERR   = -1,
    CSIT_STAY      = 0,
    CSIT_RET_CONT  = 1,
    CSIT_RET_DONE  = 2,
    CSIT_RET_DEOPT = 3,
    CSIT_RET_RET   = 4
};

#if defined(__x86_64__) || defined(_M_X64)
#define CSIT_ARCH_X64 1
#if defined(__GNUC__) || defined(__clang__)
#define CSIT_MS_ABI __attribute__((ms_abi))
#else
#define CSIT_MS_ABI
#endif
#else
#define CSIT_ARCH_X64 0
#define CSIT_MS_ABI
#endif

typedef int (CSIT_MS_ABI *CsitEntryFn)(Vm *vm, Frame *f, const void *resume_rip, int preempt_on);

/* 单块 malloc 的已编译方法描述结构（挂在 MethodInfo.csit_meta 上，随 cf_free 释放）。
 * entry_off[pc] 记录字节码偏移 pc 对应的机器码偏移（相对于 code_base）；0 表示非指令边界。 */
typedef struct CsitMethod {
    CsitEntryFn fn;
    const uint8_t *code_base;
    uint32_t native_len;
    uint32_t bc_len;
    uint32_t entry_off[];
} CsitMethod;

/* 全局配置与生命周期接口 */
int csit_enabled(void);
uint32_t csit_threshold(void);
void *csit_alloc_exec(size_t size);
int csit_pc_in_cache(unsigned long long rip);
void csit_reset_run(void);
void csit_dump_stats_if_enabled(void);

/* 统计计数累加钩子（热路径上每帧都会经过，内联后仅在开启统计时写全局计数器） */
double csit_now_ms(void);
void csit_stat_compiled(uint32_t bc_bytes, uint32_t native_bytes);
void csit_stat_skipped(void);
void csit_stat_compile_attempt(double ms);
unsigned long csit_stat_inline_sites(void);
extern int g_csit_stats_on;
extern unsigned long g_csit_stat_enters;
extern unsigned long g_csit_stat_deopts;
static inline void csit_stat_enter(void) {
    if (__builtin_expect(g_csit_stats_on != 0, 0)) g_csit_stat_enters++;
}
static inline void csit_stat_deopt(void) {
    if (__builtin_expect(g_csit_stats_on != 0, 0)) g_csit_stat_deopts++;
}

/* 将目标方法编译为 x86_64 原生机器码并挂载到 m->csit_meta；成功返回 0，跳过/失败返回 -1 */
int csit_compile_method(Vm *vm, LoadedClass *owner, MethodInfo *m);

/* 在栈顶帧尝试直接进入 CSIT 机器码：
 * - 若未命中入口，返回 CSIT_RET_DEOPT（由解释器处理）；
 * - 否则返回 CSIT_RET_* 状态码。 */
static inline int csit_try_enter(Vm *vm, Frame *f, int preempt_on) {
#if CSIT_ARCH_X64
    const MethodInfo *m = f->method;
    if (!m || m->csit_state != 1 || !m->csit_meta) return CSIT_RET_DEOPT;
    const CsitMethod *cm = (const CsitMethod *)m->csit_meta;
    uint32_t pc = f->pc;
    if (pc >= cm->bc_len) return CSIT_RET_DEOPT;
    uint32_t off = cm->entry_off[pc];
    if (off == 0) return CSIT_RET_DEOPT;
    const void *resume_rip = (pc == 0) ? NULL : (const void *)(cm->code_base + off);
    return cm->fn(vm, f, resume_rip, preempt_on);
#else
    (void)vm; (void)f; (void)preempt_on;
    return CSIT_RET_DEOPT;
#endif
}

/* ===== 供原生机器码直接调用的 MS x64 ABI 运行期辅助函数 =====
 * at_idx 打包格式：((uint64_t)at << 16) | (uint64_t)cp_idx，使全部调用均压入 4 个寄存器参数内。
 * 返回值：CSIT_STAY(0) 表示原地完成继续原生执行，非 0 则直接作为 CsitEntryFn 返回码退出到调度层。 */
int CSIT_MS_ABI csit_rt_invokevirtual(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_invokespecial(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_invokestatic(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_invokeinterface(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_invokedynamic(Vm *vm, Frame *f, uint64_t at_idx);

int CSIT_MS_ABI csit_rt_return_void(Vm *vm, Frame *f);
int CSIT_MS_ABI csit_rt_return_val(Vm *vm, Frame *f, uint32_t op);
int CSIT_MS_ABI csit_rt_return_long(Vm *vm, Frame *f);
int CSIT_MS_ABI csit_rt_return_double(Vm *vm, Frame *f);

int CSIT_MS_ABI csit_rt_new(Vm *vm, Frame *f, CpClassRes *cr, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_newarray(Vm *vm, Frame *f, uint32_t atype, uint32_t at);
int CSIT_MS_ABI csit_rt_anewarray(Vm *vm, Frame *f, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_checkcast(Vm *vm, Frame *f, CpClassRes *cr, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_instanceof(Vm *vm, Frame *f, CpClassRes *cr, uint64_t at_idx);
int CSIT_MS_ABI csit_rt_aastore(Vm *vm, Frame *f, uint32_t at);
/* 机器码 deopt 原因统计（理由桶；0=按当前字节码 opcode 归类） */
int CSIT_MS_ABI csit_rt_note_deopt(Frame *f, uint32_t reason);

enum {
    CSIT_DEOPT_OPCODE = 0,   /* 默认：按 f->pc 处 opcode 统计 */
    CSIT_DEOPT_STACK  = 1,   /* 栈深/容量检查 */
    CSIT_DEOPT_KIND   = 2,   /* 槽 kind 检查 */
    CSIT_DEOPT_HEAP   = 3,   /* 对象句柄/堆槽检查 */
    CSIT_DEOPT_ARR    = 4,   /* 数组类型/边界检查 */
    CSIT_DEOPT_INVOKE = 5,   /* 调用点守卫 */
    CSIT_DEOPT_CAST   = 6,   /* checkcast/instanceof 守卫 */
    CSIT_DEOPT_FIELD  = 7    /* 字段类型/槽位守卫 */
};

/* 调试：内联 return 快路径命中时打印帧状态（CSG_CSIT_DBG=1 时生效） */
void CSIT_MS_ABI csit_dbg_ret(Vm *vm, Frame *f, uint64_t tag);
void CSIT_MS_ABI csit_dbg_slow(Vm *vm, uint64_t tag, uint64_t sp, CpMethodRes *mr);

/* switch 辅助：弹出栈顶 int key，返回目标字节码对应的原生恢复地址；异常/越界返回 NULL（回退解释器） */
const void *CSIT_MS_ABI csit_rt_tableswitch(Frame *f, const CsitMethod *cm, uint32_t at);
const void *CSIT_MS_ABI csit_rt_lookupswitch(Frame *f, const CsitMethod *cm, uint32_t at);

#endif /* CSIT_H */
