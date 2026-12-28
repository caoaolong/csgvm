#ifndef SYM_H
#define SYM_H

#include <stddef.h>
#include <stdint.h>

#include "ast.h"
#include "classfile.h"

/* 对标 javac com.sun.tools.javac.code.{Names,Symbol,Symtab} 与 comp.Enter 的
   符号/类型层。csgc 的「声明与使用点解耦」基础设施：

   1. sym_name()/sym_name_eq() —— 全局驻留名池（javac: util.Names）。
      同一文本整个编译期只有一个副本；比较退化为指针比较。
   2. SymClass —— 类符号（javac: Symbol.ClassSymbol）。
      模块内源码类带 AST 声明回指针（仅名称解析阶段有效，合并前撤销）；
      外部类懒加载：class 文件至多读盘+解析一次，结果常驻缓存
      （javac: Symtab + ClassReader 的 lazy completion 语义）。
   3. symtab_enter_module() —— Enter 阶段：模块类入表（javac: comp.Enter）。
   4. sym_index_* —— 通用 name→int 哈希：sema 类表索引 O(1) 化的载体。

   生命周期：symtab_reset() 在每次编译入口调用（清名池/模块条目/外部缓存）；
   名称解析结束后 symtab_clear_module() 只撤模块条目（其后 AST 合并会使
   模块条目里的 AST 指针失效），外部缓存与名池存续到编译结束，由下一次
   reset 回收。 */

/* —— 驻留名池 —— */
/* 驻留文本：同一文本返回同一指针；NULL 传入返回 NULL。
   返回值由名池拥有，存活到下一次 symtab_reset()。 */
const char *sym_name(const char *s);
/* 名称比较：二者都已驻留时指针比较；否则 strcmp 兜底。 */
int sym_name_eq(const char *a, const char *b);

/* —— 类符号 —— */
typedef struct SymClass SymClass;

struct SymClass {
    const char *name;   /* 二进制名（名池驻留副本，Symtab 拥有） */
    /* 模块内源码类：AST 声明回指针。仅在名称解析阶段（合并前）有效。 */
    const AstClass *ast;
    /* 模块内源码类：在 compiler.c 的 mod_names/mod_decls 对齐数组里的下标。
       names.c 用它复刻原线性扫描的「先声明者优先」语义。 */
    int ast_index;
    /* 外部类：解析后的 class 文件（Symtab 拥有并缓存，至多解析一次）。 */
    ClassFile *cf;
    int external;       /* 1 = 外部类（懒加载） */
    int load_attempted; /* 外部类：已尝试过读盘解析（负结果也缓存） */
};

/* —— Enter：模块内声明的类入表。
    binary_names[i]（"pkg/Name"）与 decls[i]（对应 AstClass*）按下标对齐，
    与 compiler.c 构建 mod_names/mod_decls 的同一循环顺序一致。 */
void symtab_enter_module(char *const *binary_names, int count,
                         AstClass *const *decls);

/* —— 查询 —— */
/* 按二进制名查模块类（不触发外部加载；不存在返回 NULL）。 */
SymClass *symtab_lookup(const char *binary_name);
/* 模块里是否有名为 pkg 的包（Enter 时从类名前缀建立）。 */
int symtab_module_has_package(const char *pkg);

/* —— 外部类懒加载 —— */
/* 读盘+解析至多一次，之后全部走缓存；找不到也缓存负结果。
   classpath 仅在首次尝试时使用。返回借用的 SymClass（cf 可为 NULL）。 */
SymClass *symtab_external(const char *binary_name, const char *classpath);
/* 直接取外部类的解析缓存（未加载时触发加载）；无此类返回 NULL。 */
const ClassFile *symtab_external_cf(const char *binary_name,
                                    const char *classpath);

/* 外部类派生查询（全部走缓存）：
   super：成功 0 且 buf 里是直接父类二进制名；失败 -1。
   is_interface：是接口 1；不是或查不到 0。 */
int symtab_external_super(const char *name, const char *classpath,
                          char *buf, size_t cap);
int symtab_external_is_interface(const char *name, const char *classpath);

/* —— 生命周期 —— */
/* 编译入口全量清空：名池、模块条目、外部缓存（含解析过的 ClassFile）。 */
void symtab_reset(void);
/* 名称解析结束：只撤模块条目；外部缓存与名池保留。 */
void symtab_clear_module(void);

/* —— 通用 name→int 哈希（开放寻址）——
   key 由调用方拥有（借引用）；哈希只存指针与值，不复制不释放。 */
void *sym_index_new(int expect);
int sym_index_add(void *idx, const char *name, int value); /* 重名保留先入者 */
int sym_index_get(const void *idx, const char *name);      /* 找不到返回 -1 */
void sym_index_free(void *idx);

#endif /* SYM_H */
