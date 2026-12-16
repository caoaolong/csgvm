#ifndef CODEGEN_H
#define CODEGEN_H

#include "csg.h"
#include "ir.h"

typedef struct {
    void *opaque;
    const IrProgram *program;
    void (*push_int)(void *ctx, int32_t value, Buffer *code);
    void (*push_long)(void *ctx, int64_t value, Buffer *code);
    void (*push_float)(void *ctx, float value, Buffer *code);
    void (*push_double)(void *ctx, double value, Buffer *code);
    void (*push_string)(void *ctx, const char *text, Buffer *code);
    /* CONSTANT_Class + ldc / ldc_w（类字面量 T.class） */
    void (*push_class)(void *ctx, const char *binary_name, Buffer *code);
    /* which=0 → java/lang/System.out，1 → java/lang/System.err */
    void (*getstatic_out)(void *ctx, Buffer *code, int which);
    /* no_newline=1 → print（不换行），0 → println */
    void (*invoke_println)(void *ctx, Buffer *code, IrType type, int no_newline);
    /* owner_iface=1 时用 InterfaceMethodref（接口静态方法，Java 8+） */
    void (*invoke_static)(void *ctx, Buffer *code, const char *owner,
                          const char *name, const char *desc, int owner_iface);
    void (*invoke_virtual)(void *ctx, Buffer *code, const char *owner,
                           const char *name, const char *desc);
    /* invokeinterface：count 是参数个数+1（含接收者的局部变量槽数） */
    void (*invoke_interface)(void *ctx, Buffer *code, const char *owner,
                             const char *name, const char *desc, int count);
    /* 分配数组：rank=1 → newarray/anewarray；
       rank=2/3 → multianewarray，alloc_dims 为实际压栈的维数（锯齿可少于 rank）。
       elem_cls：引用元素类二进制名（anewarray / 引用 multianewarray）；基本类型为 NULL */
    void (*new_array)(void *ctx, Buffer *code, IrType elem_type, const char *elem_cls,
                      int alloc_dims, int rank);
    void (*getstatic_field)(void *ctx, Buffer *code, const char *owner,
                            const char *name, const char *desc);
    void (*putstatic_field)(void *ctx, Buffer *code, const char *owner,
                            const char *name, const char *desc);
    void (*new_object)(void *ctx, Buffer *code, const char *class_name);
    /* owner_iface=1 时用 InterfaceMethodref：super.m() 不需要，
       但 I.super.m() 必须——那是接口方法（JVMS 6.5 invokespecial） */
    void (*invokespecial)(void *ctx, Buffer *code, const char *owner,
                          const char *name, const char *desc, int owner_iface);
    void (*getfield)(void *ctx, Buffer *code, const char *owner,
                     const char *name, const char *desc);
    void (*putfield)(void *ctx, Buffer *code, const char *owner,
                     const char *name, const char *desc);
    /* 字符串拼接：invokedynamic 到 StringConcatFactory.makeConcatWithConstants。
       recipe 用 \u0001 占位动态参数；字面量里含 \u0001/\u0002 时改放 consts。 */
    void (*invoke_dynamic_concat)(void *ctx, Buffer *code, const char *desc,
                                  const char *recipe, int recipe_len,
                                  const char *const *consts, int const_count);
    /* lambda / 方法引用：invokedynamic 到 LambdaMetafactory.metafactory。
       indy_desc 是捕获参数 + 返回接口；sam_desc 是擦除 SAM 描述符；
       inst_desc 是捕获实参特化后的 instantiatedMethodType；
       ref_kind 是 JVMS MethodHandle reference_kind（5/6/7/8/9）。 */
    void (*invoke_dynamic_lambda)(void *ctx, Buffer *code, const char *iface,
                                  const char *sam_name, const char *sam_desc,
                                  const char *inst_desc, const char *indy_desc,
                                  const char *impl_owner,
                                  const char *impl_name, const char *impl_desc,
                                  int ref_kind, int impl_owner_iface);
    void (*checkcast)(void *ctx, Buffer *code, const char *binary_name);
    void (*instanceof_cls)(void *ctx, Buffer *code, const char *binary_name);
    /* 常量池 CONSTANT_Class，写出异常表 catch_type 时需要 */
    uint16_t (*class_cp_index)(void *ctx, const char *binary_name);
} CgEnv;

typedef struct {
    uint16_t start_pc, end_pc, handler_pc, catch_type;
} CgExceptionEntry;

void cg_exc_reset(void);
void cg_exc_push(uint16_t start_pc, uint16_t end_pc, uint16_t handler_pc,
                 uint16_t catch_type);
const CgExceptionEntry *cg_exc_entries(int *count);

void cg_reset_error(void);
int cg_had_error(void);
void cg_set_source(const char *src_name);
void cg_error_at(int line, int col, const char *msg);
const IrMethod *cg_find_method(const IrProgram *program, const char *name);
IrType cg_expr_type(const IrExpr *expr, const IrProgram *program, const IrMethod *method);
void cg_emit_stmts(const IrMethod *method, Buffer *code, const CgEnv *env);
int cg_expr_stack(const IrExpr *expr);
int cg_stmts_stack(const IrStmt *stmts, int count);
/* 该语句块是否在所有执行路径上都 return（不会走到块末尾） */
int cg_stmts_always_return(const IrStmt *stmts, int count);

#endif
