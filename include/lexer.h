#ifndef LEXER_H
#define LEXER_H

#define MAX_TOKENS 4096

typedef enum {
    TK_IDENT,
    TK_NUMBER,
    TK_LITERAL,
    TK_SYMBOL,
    TK_EOF
} TokenKind;

typedef struct {
    TokenKind kind;
    char text[128];
} Token;

#endif
