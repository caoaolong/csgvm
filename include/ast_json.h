#ifndef AST_JSON_H
#define AST_JSON_H

#include "ast.h"

/* 把 AST 树序列化为格式化的 JSON 文本。
   返回由 cJSON 分配的字符串，调用者必须用 ast_json_free() 释放；失败返回 NULL。 */
char *ast_to_json(const AstProgram *program);

/* 释放 ast_to_json() 返回的文本，传 NULL 安全。 */
void ast_json_free(char *text);

#endif
