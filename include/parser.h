#ifndef PARSER_H
#define PARSER_H

#include "ir.h"
#include "lexer.h"

int parse_program(const Token *tokens, int count, const char *src_name,
                  IrProgram *program);

#endif
