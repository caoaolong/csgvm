#ifndef LOWER_H
#define LOWER_H

#include "ast.h"
#include "ir.h"

/* 把单个类的语法 AST 降为 IR：名字解析、slot、for 降糖、描述符。
   prog 提供源文件名（用于报错），ast 是被降糖的那个类。失败返回 -1。 */
int lower_program(const AstProgram *prog, const AstClass *ast, IrProgram *out);

#endif
