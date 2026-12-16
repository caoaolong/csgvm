#ifndef IR_JSON_H
#define IR_JSON_H

#include "ir.h"

char *ir_to_json(const IrProgram *program);

void ir_json_free(char *text);

#endif
