#ifndef CLASS_JSON_H
#define CLASS_JSON_H

#include "classfile.h"

/* 把 ClassFile 序列化为格式化的 JSON 文本。
   返回由 cJSON 分配的字符串，调用者必须用 class_json_free() 释放；失败返回 NULL。 */
char *class_to_json(const ClassFile *cf);

/* 释放 class_to_json() 返回的文本，传 NULL 安全。 */
void class_json_free(char *text);

#endif
