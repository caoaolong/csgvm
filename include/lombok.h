#ifndef LOMBOK_H
#define LOMBOK_H

#include "ast.h"

/* 在解析完成、名称解析之前，把源码中常见的 Lombok 注解直接改写成等价
   的 AST 成员/隐藏类，避免独立的 delombok 预处理阶段。解析失败的源文件
   不做部分变换；返回 0 表示成功。 */
int lombok_transform_program(AstProgram *program);

#endif