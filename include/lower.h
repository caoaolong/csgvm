#ifndef LOWER_H
#define LOWER_H

#include "ast.h"
#include "ir.h"

/* 把语法 AST 降为现有 IR：名字解析、slot、for 降糖。失败返回 -1。 */
int lower_program(const AstProgram *ast, IrProgram *out);

#endif
