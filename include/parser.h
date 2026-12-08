#ifndef PARSER_H
#define PARSER_H

#include "ast.h"
#include "lexer.h"

int parse_program(const Token *tokens, int count, const char *src_name,
                  AstProgram *program);

#endif
