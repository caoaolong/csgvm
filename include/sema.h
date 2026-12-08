#ifndef SEMA_H
#define SEMA_H

#include "ast.h"

/* classpath 用于解析他类静态方法签名；NULL 视为 "."。
   语义多趟：resolve → typecheck → returns。失败返回 -1。 */
int sema_analyze(AstProgram *program, const char *classpath);

#endif
