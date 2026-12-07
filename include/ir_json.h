#ifndef IR_JSON_H
#define IR_JSON_H

#include "ir.h"

/* 把 IR 树序列化为格式化的 JSON 文本。
   返回由 cJSON 分配的字符串，调用者必须用 ir_json_free() 释放；失败返回 NULL。 */
char *ir_to_json(const IrProgram *program);

/* 释放 ir_to_json() 返回的文本，传 NULL 安全。 */
void ir_json_free(char *text);

#endif
