#ifndef NAMES_H
#define NAMES_H

#include "ast.h"

/* 按 JLS 6.5.5（简化版，无 import）把编译单元里的简单类名解析成二进制名，
   并在 sema 之前一次性改写 AST。解析顺序：本单元声明 → 同包 → 隐式 java.lang
   → 默认包；都不命中则保留原名，交给 sema 报未知类型。

   解析失败（内存不足）返回 -1，AST 可能已被部分改写。 */
int resolve_unit_names(AstProgram *program, const char *classpath);

#endif