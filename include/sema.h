#ifndef SEMA_H
#define SEMA_H

#include "ast.h"

/* 语义多趟：resolve → typecheck → returns。失败返回 -1（已向 stderr 报错）。 */
int sema_analyze(AstProgram *program);

#endif
